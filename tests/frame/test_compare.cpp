/*
 *  test_compare.cpp - Check the frame compare (frame_compare.h)
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Run by run.sh. Needs neither SDL nor an emulator.
 */

#include "frame_compare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

using namespace frame_compare;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 1;
static uint32_t rnd(void)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return rng_state >> 8;
}

// A frame, its copy, and a surface that converted runs go to
struct Screen {
	uint32_t w, h, bpp, row;
	std::vector<uint8_t> now, copy, shown;
	Screen(uint32_t w_, uint32_t h_, uint32_t bpp_, uint32_t pad) : w(w_), h(h_), bpp(bpp_), row(w_ * bpp_ + pad),
		now((size_t)row * h_, 0), copy((size_t)row * h_, 0), shown((size_t)row * h_, 0) {}
	Frame frame(void) { return Frame{ now.data(), copy.data(), w, h, row }; }
	void set(uint32_t x, uint32_t y) { now[(size_t)y * row + x * bpp + rnd() % bpp] ^= 1 + rnd() % 255; }
};

static void put_run(uint8_t *dst, const uint8_t *src, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		dst[i] = (uint8_t)~src[i];
}

// What a compare of the whole frame must find, worked out the plain way,
// before the compare changes the copy
struct Expect { bool any; int x0, y0, x1, y1; uint64_t copied; };
static Expect expect_whole(const Screen &s)
{
	Expect e = { false, (int)s.w, (int)s.h, 0, 0, 0 };
	for (uint32_t y = 0; y < s.h; y++)
		for (uint32_t bx = 0; bx < s.w; bx += BOX) {
			const uint32_t bw = bx + BOX > s.w ? s.w - bx : BOX;
			if (memcmp(&s.now[(size_t)y * s.row + bx * s.bpp], &s.copy[(size_t)y * s.row + bx * s.bpp], bw * s.bpp) == 0)
				continue;
			const int by = y / BOX * BOX, bh = by + BOX > s.h ? s.h - by : BOX;
			e.any = true;
			e.copied += bw * s.bpp;
			if ((int)bx < e.x0) e.x0 = bx;
			if ((int)(bx + bw) > e.x1) e.x1 = bx + bw;
			if (by < e.y0) e.y0 = by;
			if (by + bh > e.y1) e.y1 = by + bh;
		}
	return e;
}

static bool pixels_same(const Screen &s)
{
	for (uint32_t y = 0; y < s.h; y++)
		if (memcmp(&s.now[(size_t)y * s.row], &s.copy[(size_t)y * s.row], s.w * s.bpp) != 0)
			return false;
	return true;
}

// Whole compares of random changes: the copy is brought up to date, the box
// is the one round the changed boxes, and each changed run is converted
static void test_whole(uint32_t w, uint32_t h, uint32_t bpp, uint32_t pad)
{
	Screen s(w, h, bpp, pad);
	Bands bands;
	const Convert conv = { put_run, s.shown.data(), s.row };
	for (int round = 0; round < 60; round++) {
		const int n = round % 7 == 0 ? 0 : 1 + rnd() % 5;
		for (int i = 0; i < n; i++)
			s.set(rnd() % w, rnd() % h);
		const Expect e = expect_whole(s);
		const Changed c = bands.compare(s.frame(), &conv, true);
		CHECK(c.any == e.any, "%ux%u round %d: any %d, expected %d", w, h, round, c.any, e.any);
		if (e.any)
			CHECK(c.x == e.x0 && c.y == e.y0 && c.w == e.x1 - e.x0 && c.h == e.y1 - e.y0,
				"%ux%u round %d: box %d,%d %dx%d, expected %d,%d %dx%d", w, h, round, c.x, c.y, c.w, c.h, e.x0, e.y0, e.x1 - e.x0, e.y1 - e.y0);
		CHECK(c.copied == e.copied, "%ux%u round %d: copied %llu, expected %llu", w, h, round, (unsigned long long)c.copied, (unsigned long long)e.copied);
		CHECK(c.looked_at == (uint64_t)w * bpp * h, "%ux%u round %d: looked at %llu", w, h, round, (unsigned long long)c.looked_at);
		CHECK(pixels_same(s), "%ux%u round %d: the copy is not up to date", w, h, round);
	}
	// Every byte that ever changed was converted from its last value
	bool shown_ok = true;
	for (uint32_t y = 0; y < h && shown_ok; y++)
		for (uint32_t x = 0; x < w * bpp; x++) {
			const uint8_t v = s.shown[(size_t)y * s.row + x], n = s.now[(size_t)y * s.row + x];
			if (v != 0 && v != (uint8_t)~n)
				shown_ok = false;
			if (n != 0 && v != (uint8_t)~n)
				shown_ok = false;
		}
	CHECK(shown_ok, "%ux%u: converted pixels do not match the frame", w, h);
}

// Compares of the hot part: a change where it changed of late is found, one
// elsewhere waits for the next whole compare, and a band cools down
static void test_hot(void)
{
	Screen s(640, 480, 4, 0);
	Bands bands;
	Changed c = bands.compare(s.frame(), NULL, false);		// The first is whole whatever is asked
	CHECK(!c.any && c.looked_at == 640u * 4 * 480, "first compare: looked at %llu", (unsigned long long)c.looked_at);
	s.set(100, 70);						// Band 1, box 1
	s.set(300, 100);					// Band 1, box 4
	c = bands.compare(s.frame(), NULL, true);
	CHECK(c.any && c.x == 64 && c.y == 64 && c.w == 256 && c.h == 64, "whole: %d,%d %dx%d", c.x, c.y, c.w, c.h);
	// Hot now: band 1, pixels 64 to 320
	s.set(200, 90);						// Inside
	s.set(400, 90);						// Same band, right of the hot part
	s.set(10, 300);						// Another band
	c = bands.compare(s.frame(), NULL, false);
	CHECK(c.any && c.x == 192 && c.y == 64 && c.w == 64 && c.h == 64, "hot: %d,%d %dx%d", c.x, c.y, c.w, c.h);
	CHECK(c.looked_at == 256u * 4 * 64, "hot: looked at %llu", (unsigned long long)c.looked_at);
	CHECK(!pixels_same(s), "hot: found what it should not have looked at");
	c = bands.compare(s.frame(), NULL, true);
	CHECK(c.any && c.x == 0 && c.y == 64 && c.w == 448 && c.h == 256, "whole after hot: %d,%d %dx%d", c.x, c.y, c.w, c.h);
	CHECK(pixels_same(s), "whole after hot: the copy is not up to date");
	// Band 1 is hot from 64 to 448 now (it was still hot: the parts join), band 4 from 0 to 64
	c = bands.compare(s.frame(), NULL, false);
	CHECK(!c.any && c.looked_at == (384u + 64u) * 4 * 64, "hot parts: looked at %llu", (unsigned long long)c.looked_at);
	// HOT_PASSES compares after its last change a band is still looked at, one more and it is not
	for (uint32_t i = 2; i < HOT_PASSES; i++)
		bands.compare(s.frame(), NULL, false);
	c = bands.compare(s.frame(), NULL, false);
	CHECK(c.looked_at == (384u + 64u) * 4 * 64, "still hot: looked at %llu", (unsigned long long)c.looked_at);
	c = bands.compare(s.frame(), NULL, false);
	CHECK(c.looked_at == 0, "cooled down: looked at %llu", (unsigned long long)c.looked_at);
	// Another size: whole again
	Screen t(800, 600, 2, 0);
	t.set(799, 599);
	c = bands.compare(t.frame(), NULL, false);
	CHECK(c.any && c.x == 768 && c.y == 576 && c.w == 32 && c.h == 24, "new size: %d,%d %dx%d", c.x, c.y, c.w, c.h);
}

// When compares are due
static void test_quiet(void)
{
	Quiet q;
	uint64_t t = 5000000;
	CHECK(q.due(t, 0, 0) && !q.slow(), "first compare not due");
	// Every refresh for ten seconds with nothing new
	for (int i = 0; i < 599; i++) {
		t += 16667;
		CHECK(q.due(t, 0, 0), "not due %d refreshes in", i);
		q.result(false, t);
	}
	CHECK(!q.slow(), "slow before ten seconds");
	// From then on 15 a second: of 60 refreshes a second, every fourth or fifth
	int n = 0;
	for (int i = 0; i < 600; i++) {
		t += 16667;
		if (q.due(t, 0, 0)) {
			n++;
			CHECK(q.slow(), "not slow when quiet");
			q.result(false, t);
		}
	}
	CHECK(n >= 120 && n <= 150, "%d compares in ten quiet seconds", n);
	// Host input, a picture written and a change found each bring every refresh back
	t += 16667;
	CHECK(q.due(t, 1, 0) && !q.slow(), "input did not wake it");
	t += 10000000;
	q.due(t, 1, 0);
	t += 1000;
	CHECK(!q.due(t, 1, 0), "due 1 ms after a quiet compare");
	CHECK(q.due(t, 1, 2) && !q.slow(), "a picture written did not wake it");
	t += 10000000;
	CHECK(q.due(t, 1, 2) && q.slow(), "not slow again");
	q.result(true, t);
	t += 1000;
	CHECK(q.due(t, 1, 2) && !q.slow(), "a change found did not wake it");
}

// A fixed run of changes and compares, whole and not, at three depths, and
// a digest of everything the compare gave: the number below is what the
// compare gave when it was still part of video_sdl3.cpp (e6de3798)
template <class Compare> static uint64_t digest_of_run(Compare compare)
{
	uint64_t d = 1469598103934665603ULL;
	#define MIX(v) do { d ^= (uint64_t)(v); d *= 1099511628211ULL; } while (0)
	rng_state = 20261221;
	static const uint32_t sizes[3][3] = { {1024, 768, 4}, {803, 601, 2}, {640, 470, 1} };
	for (int k = 0; k < 3; k++) {
		Screen s(sizes[k][0], sizes[k][1], sizes[k][2], k == 1 ? 6 : 0);
		const Convert conv = { put_run, s.shown.data(), s.row };
		for (int round = 0; round < 400; round++) {
			const int n = rnd() % 4;
			for (int i = 0; i < n; i++) {
				// Mostly near where the last ones were
				const uint32_t x = round % 50 < 40 ? 200 + rnd() % 150 : rnd() % s.w, y = round % 50 < 40 ? 100 + rnd() % 150 : rnd() % s.h;
				s.set(x, y);
			}
			const Changed c = compare(s.frame(), k == 1 ? &conv : NULL, round % 2 == 0 || round % 97 == 0);
			MIX(c.any); MIX(c.copied); MIX(c.looked_at);
			if (c.any) { MIX(c.x); MIX(c.y); MIX(c.w); MIX(c.h); }
		}
		for (size_t i = 0; i < s.copy.size(); i++)
			MIX(s.copy[i]);
		for (size_t i = 0; i < s.shown.size(); i++)
			MIX(s.shown[i]);
	}
	#undef MIX
	return d;
}

#ifndef TEST_COMPARE_NO_MAIN
int main(void)
{
	test_quiet();
	test_whole(1024, 768, 4, 0);
	test_whole(1000, 700, 2, 0);
	test_whole(640, 480, 1, 0);
	test_whole(70, 65, 4, 8);
	test_hot();
	Bands bands;
	const uint64_t d = digest_of_run([&](const Frame &f, const Convert *c, bool whole) { return bands.compare(f, c, whole); });
	const uint64_t was = 0x35165547f438b556ULL;
	CHECK(d == was, "digest of the fixed run %016llx, was %016llx", (unsigned long long)d, (unsigned long long)was);
	if (failures) {
		printf("frame_compare: %d checks failed\n", failures);
		return 1;
	}
	printf("frame_compare: when compares are due, whole and hot compares, and a fixed run match\n");
	return 0;
}
#endif
