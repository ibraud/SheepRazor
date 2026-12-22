/*
 *  gamma_ramp.h - The guest's gamma ramp, as a table for its pixels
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
 *  SDL 3 cannot set the host display's gamma ramp, and that would change
 *  every other program's picture too. The guest's ramp is applied to the
 *  guest's pixels on their way to the host instead (Thousands and Millions;
 *  at 256 colours and below the video driver has put the colours through
 *  the ramp already).
 *
 *  Mac OS sets a ramp of its own when it starts: the correction for the
 *  monitor it takes itself to have (9.0.4: 0, 98, 158, 209, 255 at 0, 64,
 *  128, 192, 255, which makes a tube of gamma 2.5 show 1.8). The host's
 *  display has its own correction, and the frame has always been shown
 *  without the guest's. So the first ramp set that is not the identity and
 *  runs from 0 to 255 without falling is taken as the Mac's own (the base),
 *  and pixels go through what a later ramp changes from it: a pixel is
 *  shown as the value that gives, through the base, what it gives through
 *  the ramp now. A fade to black is black, half a fade is as dark as on the
 *  Mac, and a ramp chosen in Monitors shows until the emulator quits.
 *  While the ramp is the base, or the identity before there is a base,
 *  the table changes nothing ('set' is false).
 *
 *  No SDL and nothing of the emulator, so that tests/frame can build it
 *  alone.
 */

#ifndef GAMMA_RAMP_H
#define GAMMA_RAMP_H

#include <stdint.h>

namespace gamma_ramp {

typedef uint8_t Table[3][256];				// Red, green, blue

// Where in 'base' (256 entries, not falling) the value v is, for entry i
// of a ramp (as OpenGL's gamma_invert)
int base_index(const uint8_t *base, int v, int i);

struct Ramp {
	Table lut;								// What a pixel's red, green and blue go through
	bool set = false;						// lut changes pixels
	Table base;								// The Mac's own ramp, or the identity until one is seen
	bool base_taken = false;

	// The guest has a new ramp, scaled here to percent[] of itself (red,
	// green, blue; 100: as it is). True when lut or set changed.
	bool update(const Table ramp, const int percent[3]);

	// A host word 0xAARRGGBB through the table, alpha made opaque
	uint32_t apply(uint32_t v) const
	{
		return 0xff000000 | ((uint32_t)lut[0][(v >> 16) & 0xff] << 16) | ((uint32_t)lut[1][(v >> 8) & 0xff] << 8) | lut[2][v & 0xff];
	}
};

}

#endif
