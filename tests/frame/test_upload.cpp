/*
 *  test_upload.cpp - Check the frame's way into texture memory (frame_upload.h)
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Run by run.sh. Needs neither SDL nor an emulator. Little-endian hosts.
 */

#include "frame_upload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

using namespace frame_upload;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 1;
static uint32_t rnd(void)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return rng_state >> 8;
}

// One pixel the plain way. p: the four bytes as they lie in the frame
static uint32_t want_pixel(const uint8_t *p, bool guest_order, bool masked, const gamma_ramp::Ramp *ramp, const uint8_t *m)
{
	if (masked && (!m || !*m))
		return 0;
	uint32_t a, r, g, b;
	if (guest_order) { a = p[0]; r = p[1]; g = p[2]; b = p[3]; }
	else { b = p[0]; g = p[1]; r = p[2]; a = p[3]; }
	if (ramp) {
		r = ramp->lut[0][r]; g = ramp->lut[1][g]; b = ramp->lut[2][b];
		a = 0xff;
	} else if (masked)
		a = 0xff;
	return a << 24 | r << 16 | g << 8 | b;
}

struct Case { bool guest_order, masked, with_mask, ramp; };

// A frame W by H with rows longer than its pixels, and a mask laid out for a
// wider canvas, as with more than one display
enum { W = 211, H = 67, PITCH = W * 4 + 12, MASK_STRIDE = W + 9, DST_W = 230 };

static void test_copy(const Case &k, const gamma_ramp::Ramp &ramp)
{
	std::vector<uint8_t> frame((size_t)PITCH * H), mask((size_t)MASK_STRIDE * H);
	for (size_t i = 0; i < frame.size(); i++) frame[i] = rnd();
	for (size_t i = 0; i < mask.size(); i++) mask[i] = rnd() % 3 == 0 ? 0 : rnd() % 2 ? 0xff : 1 + rnd() % 200;
	const Source src = { frame.data(), PITCH, k.guest_order, k.masked, k.ramp ? &ramp : NULL };
	const uint8_t *m = k.with_mask ? mask.data() : NULL;
	for (int round = 0; round < 40; round++) {
		Rect r;
		r.x = round == 0 ? 0 : rnd() % W; r.y = round == 0 ? 0 : rnd() % H;
		r.w = round == 0 ? W : 1 + rnd() % (W - r.x); r.h = round == 0 ? H : 1 + rnd() % (H - r.y);
		const int dst_pitch = DST_W * 4;
		std::vector<uint32_t> dst((size_t)DST_W * (r.h + 2), 0xdeadbeef);
		copy_rect(src, r, (uint8_t *)&dst[DST_W + 1], dst_pitch, m, MASK_STRIDE);
		int bad = 0, spilled = 0;
		for (int y = -1; y <= r.h; y++)
			for (int x = -1; x < DST_W - 1; x++) {
				const uint32_t got = dst[(size_t)(y + 1) * DST_W + x + 1];
				if (y < 0 || y >= r.h || x < 0 || x >= r.w) {
					spilled += got != 0xdeadbeef;
					continue;
				}
				const uint8_t *mp = k.masked && m ? &mask[(size_t)(r.y + y) * MASK_STRIDE + r.x + x] : NULL;
				bad += got != want_pixel(&frame[(size_t)(r.y + y) * PITCH + (r.x + x) * 4], k.guest_order, k.masked, k.ramp ? &ramp : NULL, mp);
			}
		CHECK(bad == 0 && spilled == 0, "guest order %d, masked %d, mask %d, ramp %d, rect %d,%d %dx%d: %d pixels wrong, %d written outside",
			k.guest_order, k.masked, k.with_mask, k.ramp, r.x, r.y, r.w, r.h, bad, spilled);
	}
}

// Two buffers written in turn show, each time, what one texture written at
// every present would show
static void test_turns(void)
{
	const int w = 96, h = 64;
	std::vector<uint32_t> frame((size_t)w * h, 0), one((size_t)w * h, 0xdeadbeef), two[2];
	two[0] = two[1] = one;
	Turns turns;
	CHECK(turns.fresh() && turns.next == 0, "not fresh at first");
	int doubles = 0;
	for (int round = 0; round < 500; round++) {
		if (round == 250) {
			turns.reset();				// New buffers, as after a change of mode
			two[0] = two[1] = one = std::vector<uint32_t>((size_t)w * h, 0xdeadbeef);
		}
		// The guest draws somewhere; the compare finds it
		Rect r;
		r.x = rnd() % w; r.y = rnd() % h; r.w = 1 + rnd() % (w - r.x); r.h = 1 + rnd() % (h - r.y);
		if (round % 9 == 0 && !turns.last.empty())
			r = turns.last;				// The same place again
		for (int y = r.y; y < r.y + r.h; y++)
			for (int x = r.x; x < r.x + r.w; x++)
				frame[(size_t)y * w + x] = rnd();
		const bool first = round == 0 || round == 250;
		const Rect all = { 0, 0, w, h };
		const Rect &o = first ? all : r;	// One texture: all of it the first time, then each rectangle
		for (int y = o.y; y < o.y + o.h; y++)
			memcpy(&one[(size_t)y * w + o.x], &frame[(size_t)y * w + o.x], (size_t)o.w * 4);
		const int i = turns.next;
		CHECK(turns.fresh() == first, "round %d: fresh %d", round, turns.fresh());
		Rect out[2];
		const int n = turns.write(r, w, h, out);
		CHECK(n == 1 || n == 2, "round %d: %d rectangles", round, n);
		doubles += n == 2;
		for (int k = 0; k < n; k++)
			for (int y = out[k].y; y < out[k].y + out[k].h; y++)
				memcpy(&two[i][(size_t)y * w + out[k].x], &frame[(size_t)y * w + out[k].x], (size_t)out[k].w * 4);
		CHECK(turns.next == (i ^ 1), "round %d: the same buffer twice", round);
		CHECK(two[i] == one, "round %d: buffer %d differs from one texture written every time", round, i);
	}
	CHECK(doubles > 100, "only %d presents wrote two rectangles", doubles);
}

// A fixed run of copies in every mode, and a digest of what they wrote: the
// number in main() is what upload_rect() gave when it was still part of
// video_sdl3.cpp (e6de3798)
template <class Copy> static uint64_t digest_of_run(Copy copy, const gamma_ramp::Ramp &ramp)
{
	uint64_t d = 1469598103934665603ULL;
	rng_state = 20261221;
	std::vector<uint8_t> frame((size_t)PITCH * H), mask((size_t)MASK_STRIDE * H);
	for (size_t i = 0; i < frame.size(); i++) frame[i] = rnd();
	for (size_t i = 0; i < mask.size(); i++) mask[i] = rnd() % 3 == 0 ? 0 : 0xff;
	for (int mode = 0; mode < 16; mode++) {
		const Case k = { (mode & 1) != 0, (mode & 2) != 0, (mode & 4) != 0, (mode & 8) != 0 };
		if (k.with_mask && !k.masked)
			continue;					// A mask is given in seamless mode only
		const Source src = { frame.data(), PITCH, k.guest_order, k.masked, k.ramp ? &ramp : NULL };
		for (int round = 0; round < 30; round++) {
			Rect r;
			r.x = rnd() % W; r.y = rnd() % H; r.w = 1 + rnd() % (W - r.x); r.h = 1 + rnd() % (H - r.y);
			std::vector<uint32_t> dst((size_t)DST_W * r.h, 0xdeadbeef);
			copy(src, r, (uint8_t *)dst.data(), DST_W * 4, k.with_mask ? mask.data() : NULL, MASK_STRIDE);
			for (size_t i = 0; i < dst.size(); i++) {
				d ^= dst[i];
				d *= 1099511628211ULL;
			}
		}
	}
	return d;
}

static void test_ramp(gamma_ramp::Ramp &ramp)
{
	gamma_ramp::Table t;
	for (int i = 0; i < 256; i++) {
		t[0][i] = i * 2 / 3; t[1][i] = 255 - i; t[2][i] = i / 2 + 100;
	}
	const int full[3] = { 100, 100, 100 };
	ramp.update(t, full);
}

#ifndef TEST_UPLOAD_NO_MAIN
int main(void)
{
	gamma_ramp::Ramp ramp;
	test_ramp(ramp);
	for (int mode = 0; mode < 16; mode++) {
		const Case k = { (mode & 1) != 0, (mode & 2) != 0, (mode & 4) != 0, (mode & 8) != 0 };
		test_copy(k, ramp);
	}
	test_turns();
	const uint64_t d = digest_of_run(copy_rect, ramp);
	const uint64_t was = 0x135652b1b2795b37ULL;
	CHECK(d == was, "digest of the fixed run %016llx, was %016llx", (unsigned long long)d, (unsigned long long)was);
	if (failures) {
		printf("frame_upload: %d checks failed\n", failures);
		return 1;
	}
	printf("frame_upload: copies plain, masked and through a ramp, two buffers in turn, and a fixed run match\n");
	return 0;
}
#endif
