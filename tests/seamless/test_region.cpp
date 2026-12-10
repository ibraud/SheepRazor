/*
 *  test_region.cpp - Check the QuickDraw region rasteriser against captured data
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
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

// Apply a raise plan to a host stack that also holds other applications'
// windows (ids >= 100), and return the result front to back.
static std::vector<uint32> apply(std::vector<uint32> stack, const std::vector<uint32> &raise)
{
	for (size_t i = 0; i < raise.size(); i++) {
		for (size_t j = 0; j < stack.size(); j++)
			if (stack[j] == raise[i]) { stack.erase(stack.begin() + j); break; }
		stack.insert(stack.begin(), raise[i]);
	}
	return stack;
}

static std::vector<uint32> ours(const std::vector<uint32> &stack)
{
	std::vector<uint32> v;
	for (size_t i = 0; i < stack.size(); i++)
		if (stack[i] < 100) v.push_back(stack[i]);
	return v;
}

static std::vector<uint32> vec(const char *s)		// "1 2 100 3"
{
	std::vector<uint32> v;
	char *end;
	for (const char *p = s; *p; p = end) {
		unsigned long n = strtoul(p, &end, 10);
		if (end == p) break;
		v.push_back((uint32)n);
	}
	return v;
}

static int test_raises(void)
{
	struct Case { const char *host, *want; int max_raises; };
	const Case cases[] = {
		{ "1 2 3", "1 2 3", 0 },				// Nothing to do
		{ "1 100 2 3", "2 1 3", 1 },			// Back window selected
		{ "1 2 100 3 4", "3 4 1 2", 2 },		// Application brought forward
		{ "1 2 3", "3 2 1", 2 },				// Reversed
		{ "1 100 2", "1 2 5", 3 },				// New window at the back
		{ "1 2", "5 1 2", 1 },					// New window in front
		{ "1 2 3", "1 3", 0 },					// Window closed
		{ "", "1 2", 2 },
	};
	int fails = 0;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		std::vector<uint32> host = vec(cases[i].host), want = vec(cases[i].want);
		std::vector<uint32> have = ours(host);
		std::vector<uint32> raise = seamless::PlanRaises(have, want);
		// New windows start somewhere in the stack; put them at the back
		for (size_t j = 0; j < want.size(); j++) {
			bool found = false;
			for (size_t m = 0; m < host.size(); m++) found |= host[m] == want[j];
			if (!found) host.push_back(want[j]);
		}
		// Closed windows leave the stack
		std::vector<uint32> kept;
		for (size_t m = 0; m < host.size(); m++) {
			bool wanted = host[m] >= 100;
			for (size_t j = 0; j < want.size(); j++) wanted |= host[m] == want[j];
			if (wanted) kept.push_back(host[m]);
		}
		std::vector<uint32> result = ours(apply(kept, raise));
		if (result != want || (int)raise.size() > cases[i].max_raises) {
			printf("FAIL: raises case %zu (host '%s', want '%s'): %zu raises\n", i, cases[i].host, cases[i].want, raise.size());
			fails++;
		}
	}
	// A region moved: an L shape, rows 10..20 x 10..30 and rows 20..30 x 10..20
	{
		static const int16 l[] = { 0, 10, 10, 30, 30,  10, 10, 30, 0x7fff,  20, 20, 30, 0x7fff,  30, 10, 20, 0x7fff,  0x7fff };
		std::vector<uint8> r;
		for (size_t i = 0; i < sizeof(l) / sizeof(l[0]); i++) {
			r.push_back((uint8)(l[i] >> 8));
			r.push_back((uint8)l[i]);
		}
		r[0] = (uint8)(r.size() >> 8); r[1] = (uint8)r.size();
		struct Count { static void span(void *ctx, int y, int x0, int x1) { int *c = (int *)ctx; c[0] += x1 - x0; c[1] += (x1 - x0) * y; c[2] += (x1 - x0) * (x0 + x1 - 1) / 2; } };
		int a[3] = { 0, 0, 0 }, b[3] = { 0, 0, 0 };
		const bool ok1 = seamless::RasteriseRegion(&r[0], r.size(), 4000, 4000, Count::span, a);
		seamless::OffsetRegion(r, 1280, 300);
		const bool ok2 = seamless::RasteriseRegion(&r[0], r.size(), 4000, 4000, Count::span, b);
		// Same area; the sums of y and of x grow by the offset times the area
		if (!ok1 || !ok2 || a[0] != 300 || b[0] != a[0] || b[1] != a[1] + 300 * a[0] || b[2] != a[2] + 1280 * a[0]) {
			printf("FAIL: region offset (%d %d %d -> %d %d %d)\n", a[0], a[1], a[2], b[0], b[1], b[2]);
			fails++;
		}
	}
	// Text conversion
	if (seamless::MacRomanToUTF8("Caf\x8e \xa5 \xaa") != "Caf\xc3\xa9 \xe2\x80\xa2 \xe2\x84\xa2") {
		printf("FAIL: MacRoman conversion\n");
		fails++;
	}
	return fails;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--pure")) {
		int f = test_raises();
		printf(f ? "FAILED\n" : "ok\n");
		return f ? 1 : 0;
	}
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
