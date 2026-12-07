/*
 *  test_region.cpp - Check the QuickDraw region rasteriser against captured data
 *
 *  SheepShaver seamless fork. GPL v2 or later.
 *
 *  Reads region hex strings, one per line, on standard input: first a
 *  layer's structure region, then the structure regions of every visible
 *  window in that layer. The Window Manager keeps a layer's region equal to
 *  the union of its windows, so rasterising both sides must give the same
 *  pixels. Run through tests/seamless/run.sh.
 */

#define SEAMLESS_NO_GUEST 1
#include "../../SheepShaver/src/seamless/seamless.cpp"

#include <stdio.h>
#include <string>
#include <iostream>

static const int W = 4096, H = 2304;

static void mark(void *ctx, int y, int x0, int x1)
{
	memset((uint8 *)ctx + (size_t)y * W + x0, 1, x1 - x0);
}

static std::vector<uint8> unhex(const std::string &s)
{
	std::vector<uint8> v;
	for (size_t i = 0; i + 1 < s.size(); i += 2)
		v.push_back((uint8)strtoul(s.substr(i, 2).c_str(), NULL, 16));
	return v;
}

int main(void)
{
	std::vector<uint8> whole((size_t)W * H, 0), parts((size_t)W * H, 0);
	std::string line;
	int n = 0, fails = 0;
	while (std::getline(std::cin, line)) {
		if (line.empty())
			continue;
		std::vector<uint8> r = unhex(line);
		if (!seamless::RasteriseRegion(&r[0], r.size(), W, H, mark, n == 0 ? &whole[0] : &parts[0])) {
			printf("FAIL: region %d malformed\n", n);
			fails++;
		}
		n++;
	}
	size_t area = 0, diff = 0;
	for (size_t i = 0; i < whole.size(); i++) {
		area += whole[i];
		diff += whole[i] != parts[i];
	}
	printf("%d regions, layer area %zu pixels, %zu pixels differ\n", n, area, diff);
	if (n < 2 || area == 0 || diff != 0)
		fails++;

	// Malformed data must be rejected, not crash
	const uint8 bad1[] = {0, 14, 0, 0, 0, 10, 0, 10, 0, 1, 0, 2};			// Row never ends
	const uint8 bad2[] = {0, 18, 0, 0, 0, 10, 0, 10, 0, 1, 0, 2, 0x7f, 0xff, 0x7f, 0xff};	// Size beyond data
	if (seamless::RasteriseRegion(bad1, sizeof(bad1), W, H, mark, &parts[0])) { printf("FAIL: bad1 accepted\n"); fails++; }
	if (seamless::RasteriseRegion(bad2, sizeof(bad2), W, H, mark, &parts[0])) { printf("FAIL: bad2 accepted\n"); fails++; }
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
