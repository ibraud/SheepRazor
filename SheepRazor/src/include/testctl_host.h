/*
 *  testctl_host.h - Scripted test control channel: what its commands ask of the video code
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The test channel calls these; the video driver (video.cpp) and the SDL 3
 *  host video code (video_sdl3.cpp) define them. Where the SDL 3 code is
 *  not built, testctl_commands.cpp has stand-ins. Include after video.h.
 */

#ifndef TESTCTL_HOST_H
#define TESTCTL_HOST_H

#include "sysdeps.h"

// --- video.cpp: the displays after the first (index 1 the second) ---

int VideoExtraCount(void);
void VideoExtraActive(int index, bool active);
void VideoExtraSize(int index, int w, int h);
// Its frame buffer (guest address, 0 if there is no such display), size,
// depth mode and driver reference number
uint32 VideoExtraBase(int index, int &w, int &h, int &depth_mode, int &refnum);
// Its row bytes and, if 'pal' is given, its colours; returns a number that
// changes when the colours do
uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal);
void VideoDisplaySize(int w, int h);		// The main display's size, as a host display change gives it
void VideoConnectChanged(void);				// Tell the guest its displays changed

// --- video_sdl3.cpp ---

void VideoRightButton(bool down);			// A host right button press or release
int VideoMouseGrabState(void);				// Bit 0 the mouse is grabbed, bit 1 it was let go
void VideoMouseLetGo(void);					// Let go of the mouse as the hotkey does
void VideoMouseHotkey(void);				// Press the grab hotkey
int VideoHostCursorShown(void);				// SDL shows the host cursor: 1, 0, or -1 not known

// The screen's gamma ramp scaled to these percentages; false where the
// host does not show the screen through a ramp
bool video_gamma_test(int r, int g, int b);
// What the host puts the screen through: 256 values each for red, green
// and blue, or NULL
const uint8 *video_gamma_ramp(void);

// Seamless mode: pretend the main display is at x,y with size w x h and a
// menu bar that leaves 'top' rows above the guest screen
void SeamlessFakeLayout(bool on, int x, int y, int w, int h, int top);
// The same for a display after the first: on 1 a stand-in, 2 no host
// display at all, 0 the real one again
void seamless_set_fake_extra(int index, int on, int x, int y, int w, int h, int top);
// What the host is given for a display after the first, as a PPM file
int seamless_canvas_shot(int index, const char *path);

#endif
