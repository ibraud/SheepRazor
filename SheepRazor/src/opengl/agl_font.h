/*
 *  agl_font.h - The glyphs of a guest font, for aglUseFont
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef AGL_FONT_H
#define AGL_FONT_H

#include <stdint.h>
#include <vector>

namespace agl_font {

// One character as glBitmap takes it: w by h bits, the bottom row first,
// each row (w + 7) / 8 bytes with the leftmost bit highest; the origin
// (the pen's place on the baseline) counted from the bottom left corner;
// and how far the pen moves to the right. A character with nothing to
// draw (a space) has w and h 0.
struct Glyph {
	int w = 0, h = 0;
	int xorig = 0, yorig = 0, xmove = 0;
	std::vector<uint8_t> bits;
};

// The 'count' characters from 'first' of the font with QuickDraw's number
// 'font', in the style 'face' and the size 'size', as QuickDraw draws them
// in one bit a pixel. False if they cannot be had. The emulator's asks the
// guest's QuickDraw (agl_font.cpp); the tests have their own.
bool Glyphs(int font, int face, int size, int first, int count, std::vector<Glyph> &out);

// The glyph in the w by h bits of a QuickDraw bitmap (top row first, rows
// of row_bytes), drawn with the pen at (pen_x, baseline): cropped to the
// bits that are set
void Crop(const uint8_t *bits, int row_bytes, int w, int h, int pen_x, int baseline, Glyph &g);

inline void Crop(const uint8_t *bits, int row_bytes, int w, int h, int pen_x, int baseline, Glyph &g)
{
	int x0 = w, x1 = 0, y0 = h, y1 = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (bits[y * row_bytes + (x >> 3)] & (0x80 >> (x & 7))) {
				if (x < x0) x0 = x;
				if (x >= x1) x1 = x + 1;
				if (y < y0) y0 = y;
				if (y >= y1) y1 = y + 1;
			}
	g.w = g.h = g.xorig = g.yorig = 0;
	g.bits.clear();
	if (x1 <= x0)
		return;
	g.w = x1 - x0;
	g.h = y1 - y0;
	g.xorig = pen_x - x0;
	g.yorig = y1 - baseline;		// The rows below the baseline
	const int rb = (g.w + 7) / 8;
	g.bits.assign((size_t)rb * g.h, 0);
	for (int y = 0; y < g.h; y++)
		for (int x = 0; x < g.w; x++) {
			const int sx = x0 + x, sy = y1 - 1 - y;
			if (bits[sy * row_bytes + (sx >> 3)] & (0x80 >> (sx & 7)))
				g.bits[(size_t)y * rb + (x >> 3)] |= 0x80 >> (x & 7);
		}
}

}

#endif
