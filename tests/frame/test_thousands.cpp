/*
 *  test_thousands.cpp - Thousands from the guest's words to the host's
 *  pixels
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The guest's Thousands pixels are big-endian words, x1555. The display
 *  copies them into its guest surface with the blitter that video_blit.cpp
 *  picks for the surface's masks (frame_convert::thousands_rmask and the
 *  others, which video_sdl3.cpp makes the surface with), and turns the
 *  surface's rows into host words with frame_convert::thousands_row. Each
 *  5-bit field must come out as the colour table of a 5-bit field gives it:
 *  its top bits repeated below it, so 0 is 0, 31 is 255 and white is
 *  white. Every colour, each at the start of a row and in rows of widths
 *  that leave pixels over before and after the loops' blocks.
 */

#include <stdio.h>
#include <string.h>
#include <vector>
#include "sysdeps.h"
#include "video.h"
#include "video_blit.h"
#include "frame_convert.h"

static int failures = 0;

static uint32 widen(uint32 v)
{
	return v << 3 | v >> 2;
}

// The host word the guest means by its pixel v
static uint32 meant(uint32 v)
{
	return 0xff000000 | widen(v >> 10 & 0x1f) << 16 | widen(v >> 5 & 0x1f) << 8 | widen(v & 0x1f);
}

// A row of w guest pixels from v0 up, through the blitter and the row
// conversion
static void row(uint32 v0, int w)
{
	std::vector<uint8> guest(2 * w);
	std::vector<uint16> surface(w + 8, 0xa5a5);
	std::vector<uint32> host(w + 2, 0x12345678);
	for (int x = 0; x < w; x++) {
		const uint32 v = (v0 + x) & 0x7fff;
		guest[2 * x] = v >> 8;
		guest[2 * x + 1] = v & 0xff;
	}
	Screen_blit((uint8 *)&surface[0], &guest[0], 2 * w);
	frame_convert::thousands_row(&host[1], &surface[0], w);
	if (host[0] != 0x12345678 || host[w + 1] != 0x12345678) {
		if (failures++ < 10)
			printf("thousands: width %d from %04x: a pixel beside the row changed\n", w, v0);
	}
	for (int x = 0; x < w; x++) {
		const uint32 v = (v0 + x) & 0x7fff, got = host[1 + x], want = meant(v);
		if (got != want && failures++ < 10)
			printf("thousands: guest %04x (%u,%u,%u of 31) came out %u,%u,%u, not %u,%u,%u\n", v,
			       v >> 10 & 0x1f, v >> 5 & 0x1f, v & 0x1f,
			       got >> 16 & 0xff, got >> 8 & 0xff, got & 0xff, want >> 16 & 0xff, want >> 8 & 0xff, want & 0xff);
	}
}

int main()
{
	VisualFormat f;
	memset(&f, 0, sizeof(f));
	f.depth = 16;							// What video_sdl3.cpp passes at Thousands
	f.Rmask = frame_convert::thousands_rmask;
	f.Gmask = frame_convert::thousands_gmask;
	f.Bmask = frame_convert::thousands_bmask;
	Screen_blitter_init(f, true, 16);
	// White first, the guest's commonest pixel
	row(0x7fff, 1);
	for (uint32 v = 0; v < 0x8000; v += 64)
		row(v, 64);
	for (int w = 1; w <= 40; w++)
		for (uint32 v = 0; v < 0x8000; v += 0x0421 * w)
			row(v, w);
	row(0, 0x8000);
	if (failures) {
		printf("thousands: %d pixels or rows wrong\n", failures);
		return 1;
	}
	printf("thousands: every colour from the guest's words to the host's pixels, as the guest means it\n");
	return 0;
}
