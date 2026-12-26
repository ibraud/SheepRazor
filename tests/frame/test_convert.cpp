/*
 *  test_convert.cpp - frame_convert.h against SDL_BlitSurface
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Every value of Thousands, every index of 256 colours under several
 *  palettes, and Millions, at widths and starts that leave pixels over
 *  before and after the loops' blocks. Each row must be what SDL_BlitSurface
 *  writes, and pixels beside the row must stay as they were. With "time" as
 *  the argument it also prints microseconds a frame for both.
 */

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "frame_convert.h"

static int failures = 0;

static void fail(const char *what, int w, int x0, int x, uint32_t got, uint32_t want)
{
	if (failures++ < 10)
		printf("FAIL %s: width %d from %d, pixel %d: %08x, SDL gives %08x\n", what, w, x0, x, got, want);
}

static double us(void) { return SDL_GetTicksNS() / 1e3; }

int main(int argc, char **argv)
{
	const bool timing = argc > 1 && !strcmp(argv[1], "time");
#if defined(_WIN32) && defined(__i386__)
	// SDL 3.4's 32-bit MinGW library faults in its SSE4.1 blit of Thousands
	// (an aligned operand on a stack that is not aligned). Its other blits
	// give the same pixels.
	SDL_SetHint(SDL_HINT_CPU_FEATURE_MASK, "-sse41");
#endif
	const int W = 65536 + 37, H = 2;
	SDL_Surface *host = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_ARGB8888);
	SDL_Surface *g16 = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_XRGB1555);
	SDL_Surface *g8 = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_INDEX8);
	SDL_Palette *pal = SDL_CreatePalette(256);
	if (!host || !g16 || !g8 || !pal) {
		printf("FAIL: SDL surfaces: %s\n", SDL_GetError());
		return 1;
	}
	std::vector<uint32_t> out(W + 64);
	srand(20261221);

	// Thousands: every value, then random ones
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			((uint16_t *)((uint8_t *)g16->pixels + y * g16->pitch))[x] = y == 0 && x < 65536 ? x : rand();
	SDL_BlitSurface(g16, NULL, host, NULL);
	// SDL 3.2 widens a field differently (the floor of v * 255 / 31, so blue 4
	// gives 0x20, not 0x21); later versions repeat the top bits, as here. With
	// such an SDL the rows are checked against rgb555_pixel instead.
	if (((const uint32_t *)host->pixels)[4] != frame_convert::rgb555_pixel(4)) {
		const int v = SDL_GetVersion();
		printf("note: SDL %d.%d.%d widens Thousands another way (blue 4 gives %08x); checking against rgb555_pixel\n",
			SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v), ((const uint32_t *)host->pixels)[4]);
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++)
				((uint32_t *)((uint8_t *)host->pixels + y * host->pitch))[x] =
					frame_convert::rgb555_pixel(((const uint16_t *)((uint8_t *)g16->pixels + y * g16->pitch))[x]);
	}
	static const int widths[] = { W, 1, 7, 15, 16, 17, 31, 33, 640, 1023 };
	for (int y = 0; y < H; y++)
		for (int wi = 0; wi < 10; wi++)
			for (int x0 = 0; x0 < 3; x0++) {
				const int w = widths[wi] - (widths[wi] == W ? x0 : 0);
				const uint16_t *s = (const uint16_t *)((uint8_t *)g16->pixels + y * g16->pitch) + x0;
				const uint32_t *want = (const uint32_t *)((uint8_t *)host->pixels + y * host->pitch) + x0;
				std::fill(out.begin(), out.end(), 0x12345678);
				frame_convert::rgb555_row(&out[8], s, w);
				for (int x = 0; x < w; x++)
					if (out[8 + x] != want[x])
						fail("Thousands", w, x0, x, out[8 + x], want[x]);
				if (out[7] != 0x12345678 || out[8 + w] != 0x12345678)
					fail("Thousands wrote outside the row", w, x0, -1, out[7], out[8 + w]);
			}
	for (uint32_t v = 0; v < 65536; v++) {
		uint16_t one = v;
		uint32_t got;
		frame_convert::rgb555_row(&got, &one, 1);
		if (got != frame_convert::rgb555_pixel(v))
			fail("Thousands, one pixel", 1, 0, v, got, frame_convert::rgb555_pixel(v));
	}

	// 256 colours: every index, under a grey ramp and random palettes
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			((uint8_t *)g8->pixels + y * g8->pitch)[x] = y == 0 && x < 256 ? x : rand() >> 4;
	for (int round = 0; round < 4; round++) {
		uint32_t lut[256];
		for (int i = 0; i < 256; i++) {
			SDL_Color &c = pal->colors[i];
			c.r = round ? rand() >> 3 : i;
			c.g = round ? rand() >> 3 : i;
			c.b = round ? rand() >> 3 : i;
			lut[i] = (uint32_t)c.a << 24 | c.r << 16 | c.g << 8 | c.b;
		}
		SDL_SetSurfacePalette(g8, pal);		// As the emulator does after changing the colours in place
		SDL_BlitSurface(g8, NULL, host, NULL);
		for (int y = 0; y < H; y++)
			for (int wi = 0; wi < 10; wi++)
				for (int x0 = 0; x0 < 3; x0++) {
					const int w = widths[wi] - (widths[wi] == W ? x0 : 0);
					const uint8_t *s = (const uint8_t *)g8->pixels + y * g8->pitch + x0;
					const uint32_t *want = (const uint32_t *)((uint8_t *)host->pixels + y * host->pitch) + x0;
					std::fill(out.begin(), out.end(), 0x12345678);
					frame_convert::index8_row(&out[8], s, lut, w);
					for (int x = 0; x < w; x++)
						if (out[8 + x] != want[x])
							fail("256 colours", w, x0, x, out[8 + x], want[x]);
					if (out[7] != 0x12345678 || out[8 + w] != 0x12345678)
						fail("256 colours wrote outside the row", w, x0, -1, out[7], out[8 + w]);
				}
	}

	// Millions: the bytes of each word turned round
	{
		std::vector<uint32_t> src(1031);
		for (size_t i = 0; i < src.size(); i++)
			src[i] = (uint32_t)rand() << 16 ^ rand();
		for (int wi = 1; wi < 10; wi++) {
			const int w = widths[wi];
			std::fill(out.begin(), out.end(), 0x12345678);
			frame_convert::swap32_row(&out[8], &src[3], w);
			for (int x = 0; x < w; x++) {
				const uint8_t *b = (const uint8_t *)&src[3 + x];
				const uint32_t want = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
				uint32_t le;				// The test's hosts are little-endian
				memcpy(&le, b, 4);
				if (out[8 + x] != SDL_Swap32(le) || SDL_Swap32(le) != want)
					fail("Millions", w, 3, x, out[8 + x], want);
			}
			if (out[7] != 0x12345678 || out[8 + w] != 0x12345678)
				fail("Millions wrote outside the row", w, 3, -1, out[7], out[8 + w]);
		}
	}

	if (timing) {
		static const int sizes[][2] = { { 1024, 768 }, { 3440, 1440 } };
		for (int k = 0; k < 2; k++) {
			const int w = sizes[k][0], h = sizes[k][1], rep = 100;
			SDL_Surface *th = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
			SDL_Surface *t16 = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XRGB1555);
			SDL_Surface *t8 = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_INDEX8);
			std::vector<uint32_t> t32((size_t)w * h), o32((size_t)w * h);
			uint32_t lut[256];
			for (int i = 0; i < 256; i++)
				lut[i] = 0xff000000 | pal->colors[i].r << 16 | pal->colors[i].g << 8 | pal->colors[i].b;
			SDL_SetSurfacePalette(t8, pal);
			for (int i = 0; i < t16->pitch * h; i++) ((uint8_t *)t16->pixels)[i] = rand();
			for (int i = 0; i < t8->pitch * h; i++) ((uint8_t *)t8->pixels)[i] = rand();
			for (size_t i = 0; i < t32.size(); i++) t32[i] = rand();
			double t0 = us();
			for (int r = 0; r < rep; r++) SDL_BlitSurface(t16, NULL, th, NULL);
			double t1 = us();
			for (int r = 0; r < rep; r++)
				for (int y = 0; y < h; y++)
					frame_convert::rgb555_row((uint32_t *)((uint8_t *)th->pixels + y * th->pitch), (const uint16_t *)((uint8_t *)t16->pixels + y * t16->pitch), w);
			double t2 = us();
			for (int r = 0; r < rep; r++) SDL_BlitSurface(t8, NULL, th, NULL);
			double t3 = us();
			for (int r = 0; r < rep; r++)
				for (int y = 0; y < h; y++)
					frame_convert::index8_row((uint32_t *)((uint8_t *)th->pixels + y * th->pitch), (const uint8_t *)t8->pixels + y * t8->pitch, lut, w);
			double t4 = us();
			for (int r = 0; r < rep; r++)
				for (int y = 0; y < h; y++)
					frame_convert::swap32_row(&o32[(size_t)y * w], &t32[(size_t)y * w], w);
			double t5 = us();
			printf("%dx%d, microseconds a frame: Thousands SDL %.0f, here %.0f; 256 colours SDL %.0f, here %.0f; Millions %.0f\n",
				w, h, (t1 - t0) / rep, (t2 - t1) / rep, (t3 - t2) / rep, (t4 - t3) / rep, (t5 - t4) / rep);
		}
	}
	if (failures) {
		printf("%d pixels differ\n", failures);
		return 1;
	}
	printf("frame_convert: Thousands, 256 colours and Millions rows match SDL_BlitSurface\n");
	return 0;
}
