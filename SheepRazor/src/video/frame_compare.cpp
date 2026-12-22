/*
 *  frame_compare.cpp - Finding what the guest has changed in its frame
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "frame_compare.h"

#include <string.h>
#include <algorithm>

namespace frame_compare {

Changed Bands::compare(const Frame &f, const Convert *convert, bool whole)
{
	Changed out = { false, 0, 0, 0, 0, 0, 0 };
	uint32_t rx0 = f.width, ry0 = f.height, rx1 = 0, ry1 = 0;	// The box round the changed boxes

	const uint32_t n_y_boxes = (f.height + BOX - 1) / BOX;
	const uint32_t bytes_per_row = f.row_bytes;
	const uint32_t bytes_per_pixel = bytes_per_row / f.width;
	if (bands.size() != n_y_boxes || width != f.width) {
		bands.assign(n_y_boxes, Band{0, 0, 0});
		width = f.width;
		pass = 0;
		whole = true;
	}
	if (++pass == 0) {						// Wrapped round: start again
		bands.assign(n_y_boxes, Band{0, 0, 0});
		pass = 1;
		whole = true;
	}
	for (uint32_t y = 0; y < f.height; y += BOX) {
		uint32_t h = BOX;
		if (h > f.height - y)
			h = f.height - y;
		// The part of this band to look at: all of it, or where it changed of late
		Band &band = bands[y / BOX];
		const bool hot = band.changed && pass - band.changed <= HOT_PASSES;
		if (!whole && !hot)
			continue;
		const uint32_t bx0 = whole ? 0 : band.x0, bx1 = whole ? f.width : band.x1;
		const uint32_t off = bx0 * bytes_per_pixel, len = (bx1 - bx0) * bytes_per_pixel;
		out.looked_at += (uint64_t)len * h;
		// Most lines are unchanged from one refresh to the next. One
		// compare per whole line finds the changed lines of this band, 1.4
		// to 2 times faster on a performance core than the compares per box
		// piece below (more on an efficiency core); those then look only at
		// the lines from the first changed one to the last. The guest draws
		// meanwhile, so the line found changed first can be the same again
		// by the time the last is looked for.
		uint32_t j0 = y, j1 = y + h;
		while (j0 < j1 && memcmp(&f.now[j0 * bytes_per_row + off], &f.copy[j0 * bytes_per_row + off], len) == 0)
			j0++;
		if (j0 == j1)
			continue;
		while (j1 > j0 + 1 && memcmp(&f.now[(j1 - 1) * bytes_per_row + off], &f.copy[(j1 - 1) * bytes_per_row + off], len) == 0)
			j1--;
		uint32_t cx0 = f.width, cx1 = 0;		// From the first box found changed to the end of the last
		for (uint32_t x = bx0; x < bx1; x += BOX) {
			uint32_t w = BOX;
			if (w > f.width - x)
				w = f.width - x;
			const int xs = w * bytes_per_pixel;
			const int xb = x * bytes_per_pixel;
			bool dirty = false;
			for (uint32_t j = j0; j < j1; j++) {
				const uint32_t yb = j * bytes_per_row;
				if (memcmp(&f.now[yb + xb], &f.copy[yb + xb], xs) != 0) {
					memcpy(&f.copy[yb + xb], &f.now[yb + xb], xs);
					if (convert)
						convert->run(convert->dst + j * convert->row_bytes + xb, f.now + yb + xb, xs);
					dirty = true;
					out.copied += xs;
				}
			}
			if (dirty) {
				rx0 = std::min(rx0, x);
				rx1 = std::max(rx1, x + w);
				ry0 = std::min(ry0, y);
				ry1 = y + h;
				if (x < cx0)
					cx0 = x;
				cx1 = x + w;
			}
		}
		if (cx1 > cx0) {
			// A compare of the whole band sets where it is hot, taking in
			// where it was if it still is; one of the hot part leaves that
			if (whole) {
				band.x0 = hot ? std::min(band.x0, cx0) : cx0;
				band.x1 = hot ? std::max(band.x1, cx1) : cx1;
			}
			band.changed = pass;
		}
	}
	if (rx1 > rx0) {
		out.any = true;
		out.x = rx0;
		out.y = ry0;
		out.w = rx1 - rx0;
		out.h = ry1 - ry0;
	}
	return out;
}

}
