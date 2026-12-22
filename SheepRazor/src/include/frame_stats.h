/*
 *  frame_stats.h - What putting guest frames on the host costs (SS_FRAME_STATS)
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
 *  SS_FRAME_STATS=1 prints to standard error, every 5 seconds, what putting
 *  guest frames on the host costs on each thread: events a second, and
 *  milliseconds a second spent. For diagnosis. Each step is timed where it
 *  is done (frame_stats::Timer, or now() and add()); report() prints.
 *  While it is off, now() is 0 and add() does nothing.
 */

#ifndef FRAME_STATS_H
#define FRAME_STATS_H

#include <atomic>
#include <stdint.h>
#include "my_sdl.h"

namespace frame_stats {

enum {
	VBL, PRESENT, LOCK_WAIT, CONVERT, UPLOAD, CLEAR, RENDER, RENDER_PRESENT, FB_LOCK, VBL_SERVICE,	// Emulation thread
	REFRESH, EVENTS, COMPARE,			// Redraw thread
	GL_READ, FRAME_WRITE,				// Emulation thread: OpenGL's read-back, writes into the guest frame
	UP_LOCK, UP_COPY, UP_UNLOCK,		// Emulation thread: the parts of UPLOAD
	PUMP, RANKS,						// Emulation thread: SDL_PumpEvents, the host window order (seamless)
	HOST_FRAME, HOST_WIN,				// Emulation thread, seamless: the host windows' pixels; of that, each window drawn
	N
};

extern std::atomic<int> on;						// Read from several threads; -1 until SS_FRAME_STATS is read
extern std::atomic<uint64_t> count[N], ns[N];
extern std::atomic<uint64_t> compare_range;		// Bytes of the frame the compares looked at (each against the copy)
extern std::atomic<uint64_t> host_win_bytes;	// Seamless: bytes given to the host windows' textures

bool read_setting(void);						// Reads SS_FRAME_STATS and sets 'on'

static inline bool enabled(void)
{
	const int o = on.load(std::memory_order_relaxed);
	return o < 0 ? read_setting() : o > 0;
}
static inline uint64_t now(void) { return enabled() ? SDL_GetTicksNS() : 0; }
static inline void add(int k, uint64_t since)
{
	if (since) {
		count[k].fetch_add(1, std::memory_order_relaxed);
		ns[k].fetch_add(SDL_GetTicksNS() - since, std::memory_order_relaxed);
	}
}
struct Timer {
	int k; uint64_t t0;
	Timer(int k_) : k(k_), t0(now()) {}
	~Timer() { add(k, t0); }
};

// Redraw thread: a compare put off, a picture still being written after
// waiting us microseconds
void write_skip(uint64_t us);

// Redraw thread: a compare that waited us microseconds for a write to end
void write_wait(uint64_t us);

// Emulation thread: a write into the guest frame has ended
void written(void);

// Redraw thread: one compare done, begun at t0; s0, s1 = the count of
// writes into the frame (odd during one) before and after
void compared(bool changed, uint64_t t0, uint32_t s0, uint32_t s1, uint64_t bytes);

// Page faults so far, in the whole process (0 when off or not counted here)
uint64_t faults(void);

// Emulation thread: a texture upload of the given size; faults0 = faults()
// before it
void uploaded(uint64_t bytes, uint64_t faults0);

// Redraw thread: print what was counted, every 5 seconds
void report(void);

}

#endif
