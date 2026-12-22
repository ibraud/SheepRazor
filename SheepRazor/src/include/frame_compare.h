/*
 *  frame_compare.h - Finding what the guest has changed in its frame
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
 *  The guest draws into its frame without telling anyone. The redraw
 *  thread compares the frame with a copy of it as last shown, brings the
 *  copy up to date and says where they differed. Here: when a compare is
 *  due (Quiet), and the compare itself (Bands). No SDL and nothing of the
 *  emulator, so that tests/frame can build it alone.
 */

#ifndef FRAME_COMPARE_H
#define FRAME_COMPARE_H

#include <stdint.h>
#include <vector>

namespace frame_compare {

// Frames are compared less often once they have stayed the same, with no
// host input, for 10 seconds. Input, a picture written by OpenGL or RAVE,
// or a change found brings back a compare at every refresh. (After a
// quarter of a second, as first made, motion the guest started on its own
// after a short pause could come up to 67 ms late.)
const uint64_t QUIET_AFTER_USEC = 10000000;		// Time with nothing new before slowing down
const uint32_t QUIET_COMPARE_HZ = 15;			// Compares a second while nothing changes

struct Quiet {									// One per frame compared, used by one thread
	uint64_t since = 0;							// Last change, input or picture written; 0 before the first compare
	uint64_t last = 0;
	int input = 0;
	uint32_t writes = 0;

	// Is a compare due now? now: the time in microseconds; input_now: a
	// count that changes with every batch of host input; writes_now: one
	// that changes with every picture the host writes into the frame.
	bool due(uint64_t now, int input_now, uint32_t writes_now)
	{
		if (since == 0)
			since = now;
		if (input_now != input) {
			input = input_now;
			since = now;
		}
		if (writes_now != writes) {
			writes = writes_now;
			since = now;
		}
		if (now - since >= QUIET_AFTER_USEC && now - last < 1000000 / QUIET_COMPARE_HZ)
			return false;
		last = now;
		return true;
	}

	// What the compare found, at time now
	void result(bool changed, uint64_t now)
	{
		if (changed)
			since = now;
	}

	// Are compares few now (after due())?
	bool slow(void) const
	{
		return last - since >= QUIET_AFTER_USEC;
	}
};

// The frame as the guest has it now, and the copy of it as last compared
struct Frame {
	const uint8_t *now;
	uint8_t *copy;
	uint32_t width, height;						// Pixels
	uint32_t row_bytes;							// Of both; a pixel takes row_bytes / width bytes
};

// Where each changed run of bytes is to be converted to, as it is found
// (Thousands, whose surface is a converted copy of the frame); rows of
// row_bytes bytes, pixels at the frame's own offsets
struct Convert {
	void (*run)(uint8_t *dst, const uint8_t *src, uint32_t length);
	uint8_t *dst;
	uint32_t row_bytes;
};

struct Changed {
	bool any;
	int x, y, w, h;								// The box round every 64 by 64 box with a change in it
	uint64_t copied;							// Bytes brought up to date in the copy
	uint64_t looked_at;							// Bytes of the frame compared, line by line
};

// A compare of the whole frame at every refresh reads the frame and its
// copy from end to end, 39 MB for 3440x1430 in millions of colours, 120
// times a second in seamless mode, while what changes is mostly where it
// changed a moment ago. So the caller may ask for a compare that looks only
// at the bands of 64 lines that changed within the last HOT_PASSES compares,
// and in each only from the first box that changed to the last. A change
// somewhere new is then found by the next compare of the whole frame.
const uint32_t BOX = 64;						// Lines of a band, pixels of a box
const uint32_t HOT_PASSES = 120;				// A band stays hot for this many compares after its last change

class Bands {
public:
	// Compare f.now with f.copy, bring the copy up to date where they
	// differ and say where that was. whole: look at all of the frame, else
	// only where it changed of late. A frame of another size than the last
	// one is always compared whole.
	Changed compare(const Frame &f, const Convert *convert, bool whole);

private:
	struct Band {
		uint32_t x0, x1;						// Pixels, from the first box that changed to the end of the last
		uint32_t changed;						// The compare that last found a change here (0: none yet)
	};
	std::vector<Band> bands;
	uint32_t width = 0;
	uint32_t pass = 0;
};

}

#endif
