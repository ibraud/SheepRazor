/*
 *  frame_upload.h - The frame's 32-bit pixels on their way into a texture
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  copy_rect() writes one rectangle of the frame into texture memory as
 *  host words 0xAARRGGBB: as it is, through the guest's gamma ramp, and in
 *  seamless mode with the pixels outside guest windows made transparent.
 *  Turns says what to write when two buffers are written in turn.
 *
 *  No SDL and nothing of the emulator, so that tests/frame can build it
 *  alone.
 */

#ifndef FRAME_UPLOAD_H
#define FRAME_UPLOAD_H

#include <stdint.h>
#include "gamma_ramp.h"

namespace frame_upload {

struct Rect {
	int x, y, w, h;
	bool empty(void) const { return w <= 0 || h <= 0; }
	// Whether this one holds all of b
	bool holds(const Rect &b) const { return b.x >= x && b.y >= y && b.x + b.w <= x + w && b.y + b.h <= y + h; }
};

// The frame as 32-bit pixels: the guest's own at Millions, or the surface
// lower depths are converted into
struct Source {
	const uint8_t *pixels;
	int pitch;							// Bytes a row
	bool guest_order;					// Bytes A, R, G, B in memory, as the guest has them; else host words
	bool masked;						// Seamless mode: only pixels the mask has set show
	const gamma_ramp::Ramp *ramp;		// The pixels go through it, or NULL
};

// Copy rectangle r of the frame into texture memory, dst being where its
// top left pixel goes. With src.masked, pixels the mask has clear become
// fully transparent, and all of them without a mask; mask is the seamless
// mask at the frame's top left (mask_stride bytes a row), or NULL.
void copy_rect(const Source &src, const Rect &r, uint8_t *dst, int dst_pitch, const uint8_t *mask, int mask_stride);

// Two buffers written in turn, one shown while the other is written (the
// GPU may still be reading the one presented last). The one written has
// missed what the last present wrote into the other, so it gets that
// rectangle too.
struct Turns {
	bool whole[2];						// Not written yet: write all of it
	int next;							// The one to write next
	Rect last;							// What the last present wrote

	Turns() { reset(); }

	// Both buffers are new
	void reset(void)
	{
		whole[0] = whole[1] = true;
		next = 0;
		last = Rect{0, 0, 0, 0};
	}

	// Neither has been written yet
	bool fresh(void) const { return whole[0] && whole[1]; }

	// For a present of rectangle r of a frame w by h: the rectangles to
	// write into buffer 'next', in order (one or two, in out). Then that
	// buffer is the one to show, and the other is next.
	int write(const Rect &r, int w, int h, Rect out[2]);
};

}

#endif
