/*
 *  test_region.cpp - A QuickDraw region as a mask of pixels (rave_region.h)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "rave_region.h"

#include <stdio.h>
#include <initializer_list>

static int failures = 0, checks = 0;

// A region from its 16-bit words
static std::vector<uint8_t> words(std::initializer_list<int> w)
{
	std::vector<uint8_t> b;
	for (int v : w) {
		b.push_back((v >> 8) & 0xff);
		b.push_back(v & 0xff);
	}
	return b;
}

// The mask over w by h at (left, top) is 1 exactly where inside(x, y) says, in the region's coordinates
template <typename Inside>
static void expect(const char *what, const std::vector<uint8_t> &rgn, int left, int top, int w, int h, Inside inside)
{
	std::vector<uint8_t> mask(3, 7);
	rave::region_mask(&rgn[0], left, top, w, h, mask);
	checks++;
	if (mask.size() != (size_t)(w * h)) {
		failures++;
		printf("FAIL %s: the mask has %zu bytes\n", what, mask.size());
		return;
	}
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			checks++;
			const bool want = inside(x + left, y + top);
			if ((mask[y * w + x] == 1) != want || mask[y * w + x] > 1) {
				if (failures++ < 20)
					printf("FAIL %s at %d,%d: %d\n", what, x + left, y + top, mask[y * w + x]);
			}
		}
}

int main()
{
	// top, left, bottom, right
	const std::vector<uint8_t> rect = words({ 10, 4, 6, 12, 20 });
	expect("a rectangle", rect, 0, 0, 32, 16, [](int x, int y) { return x >= 6 && x < 20 && y >= 4 && y < 12; });
	expect("a rectangle, from inside it", rect, 10, 8, 32, 16, [](int x, int y) { return x < 20 && y < 12; });
	expect("a rectangle, all outside", rect, 40, 40, 8, 8, [](int, int) { return false; });
	expect("a rectangle as wide as coordinates go", words({ 10, -32768, -32768, 32767, 32767 }), -5, -5, 16, 16,
		[](int, int) { return true; });
	expect("an empty rectangle", words({ 10, 0, 0, 0, 0 }), 0, 0, 8, 8, [](int, int) { return false; });

	// (10,10) to (60,30) with (30,30) to (60,50) below it
	const std::vector<uint8_t> steps = words({ 38, 10, 10, 50, 60,
		10, 10, 60, 0x7fff,
		30, 10, 30, 0x7fff,
		50, 30, 60, 0x7fff,
		0x7fff });
	const auto in_steps = [](int x, int y) {
		return (x >= 10 && x < 60 && y >= 10 && y < 30) || (x >= 30 && x < 60 && y >= 30 && y < 50);
	};
	expect("steps", steps, 0, 0, 70, 60, in_steps);
	expect("steps, from the middle", steps, 25, 25, 20, 10, in_steps);
	expect("steps, from above and left", steps, -20, -20, 100, 100, in_steps);

	// A hole: (0,0) to (8,8) without (2,2) to (6,6)
	const std::vector<uint8_t> hole = words({ 44, 0, 0, 8, 8,
		0, 0, 8, 0x7fff,
		2, 2, 6, 0x7fff,
		6, 2, 6, 0x7fff,
		8, 0, 8, 0x7fff,
		0x7fff });
	expect("a rectangle with a hole", hole, 0, 0, 8, 8,
		[](int x, int y) { return !(x >= 2 && x < 6 && y >= 2 && y < 6); });

	// The size ends within the second row: the first row holds to the bottom, and nothing past the size is read
	std::vector<uint8_t> cut = steps;
	cut[1] = 22;
	expect("a region its size cuts short", cut, 0, 0, 70, 60, [](int x, int y) { return x >= 10 && x < 60 && y >= 10 && y < 30; });
	cut[1] = 18;	// After the first row: it holds to the region's bottom
	expect("a region cut after its first row", cut, 0, 0, 70, 60, [](int x, int y) { return x >= 10 && x < 60 && y >= 10 && y < 50; });
	cut[1] = 16;	// Within the first row: the row never ends
	expect("a region cut within its first row", cut, 0, 0, 70, 60, [](int, int) { return false; });

	printf("regions: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
