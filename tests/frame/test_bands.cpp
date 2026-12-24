/*
 *  test_bands.cpp - Check rows worked on in bands (row_bands.h)
 *
 *  Part of SheepRazor.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Run by run.sh. Needs neither SDL nor an emulator. Every row is done
 *  once and only once, for row counts and thread counts around the limits,
 *  and a copy through frame_upload::copy_rect in bands (plain, masked and
 *  through a ramp) is the same, byte for byte, as the copy in one pass.
 */

#include "row_bands.h"
#include "frame_upload.h"

#include <stdio.h>
#include <string.h>
#include <atomic>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct Count { std::vector<std::atomic<int>> *seen; std::atomic<int> calls; };

struct Copy { frame_upload::Source src; frame_upload::Rect r; uint8_t *dst; int pitch; const uint8_t *mask; int mask_stride; };

int main(void)
{
	// Never destroyed, as in the emulator: the helpers are detached and wait
	// on the pool's condition for good, and glibc's pthread_cond_destroy
	// waits for every waiter to leave (the test then never ended on Linux)
	row_bands::Pool &pool = *new row_bands::Pool;
	int runs = 0;
	for (int threads = 1; threads <= 8; threads++)
		for (int rows : { 0, 1, 2, 31, 32, 63, 64, 65, 255, 768, 1201 })
			for (int min_rows : { 1, 32, 100 }) {
				std::vector<std::atomic<int>> seen(rows);
				for (auto &s : seen) s = 0;
				Count c = { &seen, {0} };
				pool.run(rows, min_rows, threads, [](void *ctx, int first, int n) {
					Count &c = *(Count *)ctx;
					c.calls++;
					for (int y = first; y < first + n; y++) (*c.seen)[y]++;
				}, &c);
				int bad = 0;
				for (auto &s : seen) bad += s != 1;
				CHECK(bad == 0, "threads %d rows %d min %d: %d rows not done once", threads, rows, min_rows, bad);
				CHECK(c.calls <= (threads > 1 ? threads * 2 : 1), "threads %d rows %d: %d bands", threads, rows, c.calls.load());
				runs++;
			}

	// The copy in bands against the copy in one pass
	enum { W = 517, H = 389, PITCH = W * 4 + 20, MASK_STRIDE = W + 7 };
	std::vector<uint8_t> frame((size_t)PITCH * H), mask((size_t)MASK_STRIDE * H);
	uint32_t s = 12345;
	for (auto &b : frame) { s = s * 1664525u + 1013904223u; b = s >> 24; }
	for (auto &b : mask) { s = s * 1664525u + 1013904223u; b = (s >> 24) % 3 ? 0xff : 0; }
	gamma_ramp::Ramp ramp;
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < 256; i++) ramp.lut[c][i] = (uint8_t)(i * (c + 2) / 5);
	ramp.set = true;
	int copies = 0;
	for (int guest = 0; guest < 2; guest++)
		for (int kind = 0; kind < 3; kind++)			// plain, masked, through the ramp
			for (int threads = 2; threads <= 5; threads++) {
				const frame_upload::Source src = { frame.data(), PITCH, guest != 0, kind == 1, kind == 2 ? &ramp : NULL };
				const frame_upload::Rect r = { 3, 5, W - 9, H - 11 };
				const int pitch = r.w * 4 + 8;
				std::vector<uint8_t> one((size_t)pitch * r.h, 0xa5), bands((size_t)pitch * r.h, 0xa5);
				const uint8_t *m = kind == 1 ? mask.data() : NULL;
				frame_upload::copy_rect(src, r, one.data(), pitch, m, MASK_STRIDE);
				Copy c = { src, r, bands.data(), pitch, m, MASK_STRIDE };
				pool.run(r.h, 32, threads, [](void *ctx, int first, int n) {
					const Copy &c = *(const Copy *)ctx;
					frame_upload::copy_rect(c.src, frame_upload::Rect{c.r.x, c.r.y + first, c.r.w, n}, c.dst + (size_t)first * c.pitch,
						c.pitch, c.mask, c.mask_stride);
				}, &c);
				CHECK(one == bands, "guest order %d kind %d threads %d: the copy in bands differs", guest, kind, threads);
				copies++;
			}
	// Threads by the host's processors: no helpers below four, never more than four
	for (int cores = 0; cores <= 256; cores++) {
		const int t = row_bands::threads_for_cores(cores);
		CHECK(t == (cores < 4 ? 1 : cores < 8 ? 2 : 4), "%d processors give %d threads", cores, t);
	}
	{
		const int t = row_bands::threads_wanted();
		CHECK(t >= 1 && t <= 8 && t == row_bands::threads_wanted(), "threads_wanted() gives %d", t);
	}
	if (failures) {
		printf("row_bands: %d FAILED\n", failures);
		return 1;
	}
	printf("row_bands: %d runs do every row once; %d copies in bands match the copy in one pass\n", runs, copies);
	return 0;
}
