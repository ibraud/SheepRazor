/*
 *  test_pixels.cpp - nqd_pixels.h against a plain pixel-by-pixel reference
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  The fill, the inversion and every copy mode that gfxaccel.cpp draws run
 *  on small pixel maps of 8, 16 and 32 bits with random and extreme pixels,
 *  at every alignment, with padded rows, from the top and from the bottom.
 *  The reference works on pixel values (big-endian, as the guest holds
 *  them) from the rules QuickDraw's own results gave; every byte of the
 *  destination, inside the rectangle or not, must come out the same.
 *  srcCopy also runs with the source and the destination overlapping in one
 *  pixel map. The table of modes drawn at each depth is checked as well.
 *  Last come rows on both sides of 32767 bytes, the length at which a row
 *  counted in 16 bits wraps (as the fill's was before nqd_pixels.h).
 */

#include "../../SheepRazor/src/include/nqd_pixels.h"

#include <random>
#include <stdio.h>
#include <vector>

namespace {

typedef std::mt19937 Rng;
int failures = 0, cases = 0;

uint32_t rand_word(Rng &rng)
{
	// Extremes often, so that the colour bits and the bits above them are all seen
	static const uint32_t ext[] = { 0x00000000, 0xffffffff, 0xff000000, 0x00ffffff,
		0x80008000, 0x7fff7fff, 0x00010001, 0xfffefffe, 0x55555555, 0xaaaaaaaa };
	if (rng() % 3 == 0)
		return ext[rng() % (sizeof(ext) / sizeof(ext[0]))];
	return (uint32_t)rng();
}

// A pixel map: rows of row_bytes bytes, pixels of pb bytes, big-endian
struct Map {
	int pb, row_bytes, rows;
	std::vector<uint8_t> bytes;
	Map(int pb_, int row_bytes_, int rows_, Rng &rng) : pb(pb_), row_bytes(row_bytes_), rows(rows_), bytes(row_bytes_ * rows_)
	{
		for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
			const uint32_t w = rand_word(rng);
			memcpy(&bytes[i], &w, 4);
		}
	}
	uint32_t get(int x, int y) const
	{
		uint32_t v = 0;
		for (int i = 0; i < pb; i++)
			v = (v << 8) | bytes[y * row_bytes + x * pb + i];
		return v;
	}
	void put(int x, int y, uint32_t v)
	{
		for (int i = pb - 1; i >= 0; i--, v >>= 8)
			bytes[y * row_bytes + x * pb + i] = (uint8_t)v;
	}
	uint8_t *at(int x, int y) { return &bytes[y * row_bytes + x * pb]; }
};

uint32_t whole(int pb) { return pb == 1 ? 0xff : pb == 2 ? 0xffff : 0xffffffffu; }
uint32_t colour(int pb) { return pb == 1 ? 0xff : pb == 2 ? 0x7fff : 0x00ffffffu; }

// What a mode gives for one pixel; false when QuickDraw keeps the mode
bool reference_pixel(int mode, int pb, uint32_t s, uint32_t d, uint32_t back, uint32_t *out)
{
	const uint32_t m = colour(pb), all = whole(pb);
	if (mode == 36) {
		*out = s == back ? d : s;
		return true;
	}
	if (pb == 1) {
		switch (mode) {
		case 1: *out = s | d; return true;				// srcOr
		case 2: *out = s ^ d; return true;				// srcXor
		case 3: *out = (~s & d) & all; return true;		// srcBic
		case 5: *out = (~s | d) & all; return true;		// notSrcOr
		case 6: *out = ~(s ^ d) & all; return true;		// notSrcXor
		case 7: *out = s & d; return true;				// notSrcBic
		}
		return false;
	}
	switch (mode) {
	case 1: *out = s & d; return true;
	case 2: *out = s ^ d ^ m; return true;
	case 3: *out = (s ^ m) | d; return true;
	case 4: *out = s ^ m; return true;
	case 5: *out = (s ^ m) & d; return true;
	case 6: *out = s ^ d; return true;
	case 7: *out = s | d; return true;
	}
	return false;
}

void check(const char *what, int pb, int a, int b, int c, const Map &got, const Map &want)
{
	cases++;
	if (got.bytes == want.bytes)
		return;
	failures++;
	size_t i = 0;
	while (got.bytes[i] == want.bytes[i])
		i++;
	if (failures <= 20)
		fprintf(stderr, "FAIL %s: %d-byte pixels, case %d %d %d: byte %zu (row %zu, column %zu) is %02x, should be %02x\n",
			what, pb, a, b, c, i, i / want.row_bytes, i % want.row_bytes, got.bytes[i], want.bytes[i]);
}

const int pixel_bytes[] = { 1, 2, 4 };

void test_fill(Rng &rng)
{
	for (int pi = 0; pi < 3; pi++) {
		const int pb = pixel_bytes[pi];
		for (int width = 0; width <= 75; width++)
			for (int x = 0; x < 9; x++) {
				const int height = 1 + rng() % 4, y = rng() % 3;
				Map got(pb, (x + width + 3) * pb + rng() % 5, y + height + 2, rng);
				Map want = got;
				// The pen holds the pixel repeated to 32 bits
				uint8_t pen[4];
				const uint32_t pixel = rand_word(rng) & whole(pb);
				for (int i = 0; i < 4; i++)
					pen[i] = (uint8_t)(pixel >> (8 * (pb - 1 - i % pb)));
				uint32_t color;
				memcpy(&color, pen, 4);
				for (int j = 0; j < height; j++)
					for (int i = 0; i < width; i++)
						want.put(x + i, y + j, pixel);
				nqd_fill_rect(got.at(x, y), got.row_bytes, pb, width, height, color);
				check("fill", pb, width, x, height, got, want);
			}
	}
}

void test_invert(Rng &rng)
{
	for (int pi = 0; pi < 3; pi++) {
		const int pb = pixel_bytes[pi];
		for (int width = 0; width <= 40; width++)
			for (int x = 0; x < 5; x++) {
				const int height = 1 + rng() % 4, y = rng() % 3;
				Map got(pb, (x + width + 3) * pb + rng() % 5, y + height + 2, rng);
				Map want = got;
				for (int j = 0; j < height; j++)
					for (int i = 0; i < width; i++)
						want.put(x + i, y + j, want.get(x + i, y + j) ^ colour(pb));
				nqd_invert_rect(got.at(x, y), got.row_bytes, pb, width, height);
				check("invert", pb, width, x, height, got, want);
			}
	}
}

// The modes: the table of those drawn, and each one's pixels, between two
// pixel maps, from the top and from the bottom
void test_modes(Rng &rng)
{
	for (int pi = 0; pi < 3; pi++) {
		const int pb = pixel_bytes[pi];
		for (int mode = 0; mode < 64; mode++) {
			uint32_t dummy;
			const bool drawn = reference_pixel(mode, pb, 0, 0, 0, &dummy);
			cases++;
			if (nqd_mode_drawn(mode, pb * 8) != drawn) {
				failures++;
				fprintf(stderr, "FAIL mode table: mode %d at %d bits is %s\n", mode, pb * 8, drawn ? "not drawn" : "drawn");
				continue;
			}
			if (!drawn && mode != 0)
				continue;
			for (int n = 0; n < 60; n++) {
				const int width = rng() % 20, height = 1 + rng() % 5;
				const int sx = rng() % 4, sy = rng() % 3, dx = rng() % 4, dy = rng() % 3;
				Map src(pb, (sx + width + 2) * pb + rng() % 5, sy + height + 2, rng);
				Map got(pb, (dx + width + 2) * pb + rng() % 5, dy + height + 2, rng);
				Map want = got;
				// The background pixel: often one that the source holds
				uint32_t back = rand_word(rng) & whole(pb);
				if (width && rng() % 2)
					back = src.get(sx + rng() % width, sy + rng() % height);
				uint8_t pen[4];
				for (int i = 0; i < 4; i++)
					pen[i] = (uint8_t)(back >> (8 * (pb - 1 - i % pb)));
				for (int j = 0; j < height; j++)
					for (int i = 0; i < width; i++) {
						uint32_t out = src.get(sx + i, sy + j);
						if (mode != 0)
							reference_pixel(mode, pb, out, want.get(dx + i, dy + j), back, &out);
						want.put(dx + i, dy + j, out);
					}
				const bool down = rng() % 2;
				if (down)
					nqd_blit_rect(mode, pen, src.at(sx, sy), got.at(dx, dy), src.row_bytes, got.row_bytes, pb, width, height);
				else
					nqd_blit_rect(mode, pen, src.at(sx, sy + height - 1), got.at(dx, dy + height - 1), -src.row_bytes, -got.row_bytes, pb, width, height);
				check("copy", pb, mode, n, down, got, want);
			}
		}
	}
}

// srcCopy inside one pixel map, the two rectangles overlapping: from the
// top when the destination is above or level, else from the bottom, as
// QuickDraw's sign of the row bytes says
void test_overlap(Rng &rng)
{
	for (int pi = 0; pi < 3; pi++) {
		const int pb = pixel_bytes[pi];
		for (int n = 0; n < 400; n++) {
			const int width = 1 + rng() % 12, height = 1 + rng() % 6;
			const int sx = 3 + rng() % 4, sy = 3 + rng() % 4;
			const int dx = sx - 3 + rng() % 7, dy = sy - 3 + rng() % 7;
			Map got(pb, (10 + width) * pb + rng() % 5, 10 + height, rng);
			const Map before = got;
			Map want = got;
			for (int j = 0; j < height; j++)
				for (int i = 0; i < width; i++)
					want.put(dx + i, dy + j, before.get(sx + i, sy + j));
			const uint8_t pen[4] = { 0, 0, 0, 0 };
			if (dy <= sy)
				nqd_blit_rect(0, pen, got.at(sx, sy), got.at(dx, dy), got.row_bytes, got.row_bytes, pb, width, height);
			else
				nqd_blit_rect(0, pen, got.at(sx, sy + height - 1), got.at(dx, dy + height - 1), -got.row_bytes, -got.row_bytes, pb, width, height);
			check("overlapping copy", pb, n, dx - sx, dy - sy, got, want);
		}
	}
}

// Rows of 32764 to 36000 bytes: the fill, the inversion, srcCopy and srcXor.
// No pixel map of QuickDraw's has such rows (rowBytes holds 14 bits), but
// the hooks' record could ask for them, and the length must not wrap
void test_wide(Rng &rng)
{
	static const int lengths[] = { 32764, 32768, 32772, 36000 };
	for (int pi = 0; pi < 3; pi++) {
		const int pb = pixel_bytes[pi];
		for (int li = 0; li < 4; li++) {
			const int width = lengths[li] / pb, x = 1 + rng() % 3, height = 2;
			Map got(pb, (x + width + 2) * pb + rng() % 5, height + 2, rng);
			Map want = got;
			uint8_t pen[4];
			const uint32_t pixel = rand_word(rng) & whole(pb);
			for (int i = 0; i < 4; i++)
				pen[i] = (uint8_t)(pixel >> (8 * (pb - 1 - i % pb)));
			uint32_t color;
			memcpy(&color, pen, 4);
			for (int j = 0; j < height; j++)
				for (int i = 0; i < width; i++)
					want.put(x + i, 1 + j, pixel);
			nqd_fill_rect(got.at(x, 1), got.row_bytes, pb, width, height, color);
			check("wide fill", pb, width, x, height, got, want);

			for (int j = 0; j < height; j++)
				for (int i = 0; i < width; i++)
					want.put(x + i, 1 + j, want.get(x + i, 1 + j) ^ colour(pb));
			nqd_invert_rect(got.at(x, 1), got.row_bytes, pb, width, height);
			check("wide invert", pb, width, x, height, got, want);

			static const int modes[] = { 0, 2 };
			for (int mi = 0; mi < 2; mi++) {
				const Map src(pb, (width + 3) * pb, height + 1, rng);
				for (int j = 0; j < height; j++)
					for (int i = 0; i < width; i++) {
						uint32_t out;
						if (!reference_pixel(modes[mi], pb, src.get(1 + i, j), want.get(x + i, 1 + j), 0, &out))
							out = src.get(1 + i, j);		// srcCopy
						want.put(x + i, 1 + j, out);
					}
				Map s = src;
				nqd_blit_rect(modes[mi], pen, s.at(1, 0), got.at(x, 1), s.row_bytes, got.row_bytes, pb, width, height);
				check("wide copy", pb, width, x, modes[mi], got, want);
			}
		}
	}
}

}

int main()
{
	Rng rng(20261221);
	test_fill(rng);
	test_invert(rng);
	test_modes(rng);
	test_overlap(rng);
	test_wide(rng);
	printf("gfxaccel pixels: %d cases, %d failed\n", cases, failures);
	return failures ? 1 : 0;
}
