/*
 *  rave_region.h - A QuickDraw region as a mask of pixels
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
 *  A RAVE draw context may be clipped to a region. A region is a size, a
 *  bounding rectangle (top, left, bottom, right) and, unless it is that
 *  rectangle, rows of (y, x x ... 0x7fff) that end with 0x7fff: every x
 *  toggles the row from there on, and a row holds until the next y. All
 *  are 16-bit and big-endian, as the guest stores them.
 *
 *  Header only, with nothing of the emulator in it, so that tests/rave can
 *  check it.
 */

#ifndef RAVE_REGION_H
#define RAVE_REGION_H

#include <stdint.h>
#include <string.h>
#include <vector>

namespace rave {

namespace region {

inline int be16s(const uint8_t *p) { return (int16_t)((p[0] << 8) | p[1]); }

// The part of a rectangle (in the region's coordinates) that is inside the mask
inline void fill_rect(std::vector<uint8_t> &mask, int left, int top, int w, int h, int r_top, int r_left, int r_bottom, int r_right)
{
	const int x0 = r_left - left < 0 ? 0 : r_left - left, x1 = r_right - left > w ? w : r_right - left;
	const int y0 = r_top - top < 0 ? 0 : r_top - top, y1 = r_bottom - top > h ? h : r_bottom - top;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			mask[y * w + x] = 1;
}

}	// namespace region

// The mask of a region over the rectangle of w by h pixels at (left, top)
// in the region's coordinates: one byte a pixel, 1 inside the region.
// Rows that the region's own size cuts short are left out.
inline void region_mask(const uint8_t *rgn, int left, int top, int w, int h, std::vector<uint8_t> &mask)
{
	using namespace region;
	const uint32_t size = (rgn[0] << 8) | rgn[1];
	const int r_top = be16s(rgn + 2), r_left = be16s(rgn + 4), r_bottom = be16s(rgn + 6), r_right = be16s(rgn + 8);
	mask.assign(w * h, 0);
	if (size <= 10) {			// A rectangle
		fill_rect(mask, left, top, w, h, r_top, r_left, r_bottom, r_right);
		return;
	}

	std::vector<uint8_t> row(w, 0);
	const uint8_t *p = rgn + 10;
	const uint8_t *const end = rgn + size;
	int y = be16s(p);
	while (p + 2 <= end && y != 0x7fff) {
		p += 2;
		for (;;) {
			if (p + 2 > end)
				return;
			const int x = be16s(p);
			p += 2;
			if (x == 0x7fff)
				break;
			for (int cx = (x - left < 0 ? 0 : x - left); cx < w; cx++)
				row[cx] ^= 1;
		}
		const int next_y = p + 2 <= end ? be16s(p) : 0x7fff;
		for (int yy = y; yy < (next_y == 0x7fff ? r_bottom : next_y); yy++) {
			const int cy = yy - top;
			if (cy >= 0 && cy < h)
				memcpy(&mask[cy * w], &row[0], w);
		}
		y = next_y;
	}
}

}

#endif
