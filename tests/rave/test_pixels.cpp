/*
 *  test_pixels.cpp - rave_pixels.h against a plain pixel-by-pixel loop
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  Random and extreme pictures, guest frames (with padded rows), positions
 *  that stick out of the frame, and clip masks (none, rectangles that are
 *  not aligned, random bytes) go through rave_present_rows and through a
 *  reference loop; every byte of the frame, written or not, must come out
 *  the same, in 16-bit and 32-bit guest pixels.
 *
 *  With "bench", the time per call for a 640 by 480 picture, 3 seconds of
 *  calls for each case, instead.
 */

#include "../../SheepRazor/src/rave/rave_pixels.h"

#include <chrono>
#include <random>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

typedef std::mt19937 Rng;

uint32_t rand_word(Rng &rng)
{
	// Extremes often, so that every channel's 0 and 255 are seen
	static const uint32_t ext[] = { 0x00000000, 0xffffffff, 0xff000000, 0x00ff0000,
		0x0000ff00, 0x000000ff, 0x80808080, 0x7f7f7f7f, 0x00000001, 0xfffffffe,
		0x1f1f1f1f, 0x20202020 };
	if (rng() % 3 == 0)
		return ext[rng() % (sizeof(ext) / sizeof(ext[0]))];
	return (uint32_t)rng();
}

// The reference: frame pixels by their own coordinates, no row tricks
void reference(std::vector<uint8_t> &frame, uint32_t base, int row_bytes, int tw, int th,
	int left, int top, int w, int h, const std::vector<uint32_t> &color,
	const std::vector<uint8_t> *clip, bool is_16)
{
	const int bpp = is_16 ? 2 : 4;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const int tx = left + x, ty = top + y;
			if (tx < 0 || tx >= tw || ty < 0 || ty >= th)
				continue;
			if (clip && !(*clip)[y * w + x])
				continue;
			const uint32_t p = color[y * w + x];
			const size_t off = base + ty * row_bytes + tx * bpp;
			if (is_16) {
				const int r = (p >> 19) & 0x1f, g = (p >> 11) & 0x1f, b = (p >> 3) & 0x1f;
				const uint32_t q = (r << 10) | (g << 5) | b;
				frame[off] = q >> 8; frame[off + 1] = q & 0xff;
			} else {
				frame[off] = p >> 24; frame[off + 1] = (p >> 16) & 0xff;
				frame[off + 2] = (p >> 8) & 0xff; frame[off + 3] = p & 0xff;
			}
		}
}

// The frame buffer: guest address = base + offset into buf
struct Frame {
	std::vector<uint8_t> buf;
	uint32_t base;
	uint8_t *host(uint32_t addr) { return &buf[addr]; }
};

int failures = 0, cases = 0;

bool one_case(Rng &rng, int kind)
{
	const bool is_16 = rng() & 1;
	const int bpp = is_16 ? 2 : 4;
	// Picture size: small and odd, sometimes wider than the frame
	const int w = 1 + rng() % 70, h = 1 + rng() % 40;
	const int tw = 1 + rng() % 90, th = 1 + rng() % 50;
	const int row_bytes = tw * bpp + (rng() % 3) * (rng() % 13);
	const int left = (int)(rng() % (tw + 2 * w + 4)) - w - 2;
	const int top = (int)(rng() % (th + 2 * h + 4)) - h - 2;
	const uint32_t base = 16 + rng() % 7;	// not aligned to anything

	std::vector<uint32_t> color(w * h);
	for (auto &c : color)
		c = rand_word(rng);

	std::vector<uint8_t> clip_store;
	const std::vector<uint8_t> *clip = NULL;
	switch (kind % 3) {
	case 0:						// no clip
		break;
	case 1: {					// an unaligned rectangle of the picture
		clip_store.assign(w * h, 0);
		const int x0 = rng() % w, y0 = rng() % h;
		const int x1 = x0 + rng() % (w - x0 + 1), y1 = y0 + rng() % (h - y0 + 1);
		for (int y = y0; y < y1; y++)
			for (int x = x0; x < x1; x++)
				clip_store[y * w + x] = 1;
		clip = &clip_store;
		break;
	}
	default:					// random mask bytes (any nonzero counts as set)
		clip_store.resize(w * h);
		for (auto &c : clip_store)
			c = rng() % 4 ? (uint8_t)(1 + rng() % 255) : 0;
		clip = &clip_store;
		break;
	}

	const size_t size = base + (size_t)row_bytes * th + 64;
	Frame got, want;
	got.base = want.base = base;
	got.buf.assign(size, 0xa5);		// the sentinel: bytes not written must stay as they were
	for (auto &b : got.buf)
		b = (uint8_t)rng();
	want.buf = got.buf;

	auto host = [&](uint32_t addr) { return &got.buf[addr]; };
	rave_present_rows(host, base, row_bytes, tw, th, left, top, w, h, color.data(),
		clip ? clip->data() : NULL, is_16);
	reference(want.buf, base, row_bytes, tw, th, left, top, w, h, color, clip, is_16);

	cases++;
	if (got.buf != want.buf) {
		size_t at = 0;
		while (got.buf[at] == want.buf[at]) at++;
		if (failures < 10)
			printf("FAIL: %s, picture %dx%d at %d,%d in a %dx%d frame (row %d), clip %s: byte %zu is %02x, want %02x\n",
				is_16 ? "16-bit" : "32-bit", w, h, left, top, tw, th, row_bytes,
				clip ? "mask" : "none", at, got.buf[at], want.buf[at]);
		failures++;
		return false;
	}
	return true;
}

void run_tests()
{
	Rng rng(20261218);
	// Every channel's extremes, one pixel a time, in both depths
	for (int is16 = 0; is16 < 2; is16++)
		for (uint32_t v : { 0u, 1u, 7u, 8u, 0x7fu, 0x80u, 0xffu })
			for (int ch = 0; ch < 4; ch++) {
				uint32_t p = 0;
				p |= (v << (8 * ch));
				std::vector<uint32_t> color(1, p);
				std::vector<uint8_t> buf_w(64, 0x33), buf_g(64, 0x33);
				rave_present_rows([&](uint32_t a) { return &buf_g[a]; }, 8, 64, 16, 1, 0, 0, 1, 1,
					color.data(), NULL, is16 != 0);
				reference(buf_w, 8, 64, 16, 1, 0, 0, 1, 1, color, NULL, is16 != 0);
				cases++;
				if (buf_g != buf_w) {
					printf("FAIL: extreme %#x in channel %d, %d-bit\n", p, ch, is16 ? 16 : 32);
					failures++;
				}
			}
	// Frames that the picture only partly covers, and clip masks, at random
	for (int i = 0; i < 20000; i++)
		one_case(rng, i);
	// Full-size pictures, the way the guest draws them
	for (int i = 0; i < 40; i++) {
		const int w = 640, h = 480;
		std::vector<uint32_t> color(w * h);
		for (auto &c : color) c = rand_word(rng);
		std::vector<uint8_t> clip(w * h);
		for (auto &c : clip) c = rng() % 5 != 0;
		const bool is16 = i & 1;
		const int bpp = is16 ? 2 : 4;
		const int row_bytes = 1024 * bpp;
		Frame got, want;
		got.base = want.base = 0;
		got.buf.assign(row_bytes * 768, 0);
		want.buf = got.buf;
		auto host = [&](uint32_t a) { return &got.buf[a]; };
		rave_present_rows(host, 0, row_bytes, 1024, 768, 37, 21, w, h, color.data(),
			(i & 2) ? clip.data() : NULL, is16);
		reference(want.buf, 0, row_bytes, 1024, 768, 37, 21, w, h, color, (i & 2) ? &clip : NULL, is16);
		cases++;
		if (got.buf != want.buf) {
			printf("FAIL: full-size picture %d\n", i);
			failures++;
		}
	}
	printf("%d cases, %d failures\n", cases, failures);
}

// Time present() on a 640 by 480 picture in a 1024 by 768 frame, 3 seconds each
void bench()
{
	Rng rng(7);
	const int w = 640, h = 480, tw = 1024, th = 768;
	std::vector<uint32_t> color(w * h);
	for (auto &c : color) c = (uint32_t)rng();
	std::vector<uint8_t> clip(w * h, 1);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			clip[y * w + x] = (x + y) % 7 != 0;
	for (int mode = 0; mode < 4; mode++) {
		const bool is16 = mode & 1;
		const bool masked = mode & 2;
		const int row_bytes = tw * (is16 ? 2 : 4);
		std::vector<uint8_t> buf(row_bytes * th + 64, 0);
		auto host = [&](uint32_t a) { return &buf[a]; };
		long calls = 0;
		auto t0 = std::chrono::steady_clock::now();
		double elapsed;
		do {
			for (int k = 0; k < 10; k++)
				rave_present_rows(host, 0, row_bytes, tw, th, 37, 21, w, h, color.data(),
					masked ? clip.data() : NULL, is16);
			calls += 10;
			elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		} while (elapsed < 3.0);
		// Read the frame back, so that the optimiser cannot drop the stores
		unsigned sum = 0;
		for (uint8_t b : buf)
			sum = sum * 31 + b;
		static volatile unsigned sink;
		sink = sum;
		printf("bench %s %s: %.1f us per call (%ld calls, sum %08x)\n", is16 ? "16-bit" : "32-bit",
			masked ? "masked" : "unmasked", elapsed * 1e6 / calls, calls, sink);
	}
}

} // namespace

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "bench")) {
		bench();
		return 0;
	}
	run_tests();
	return failures ? 1 : 0;
}
