/*
 *  video_host.h - What the host's video code offers the rest of the
 *                 emulator, besides the video driver's calls in video.h
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  The SDL 3 video code (SDL/video_sdl3.cpp) defines these. They used to
 *  be declared where they are called, one "extern" at a time; a caller
 *  includes this header instead, so that a changed signature fails to
 *  compile and not to link, or worse.
 */

#ifndef VIDEO_HOST_H
#define VIDEO_HOST_H

#include "sysdeps.h"

// The mouse (test channel): the grab as it is (bit 0 grabbed, bit 1 let go
// of with the hotkey); letting go as the hotkey does; and the hotkey itself
extern int VideoMouseGrabState(void);
extern void VideoMouseLetGo(void);
extern void VideoMouseHotkey(void);

// Whether SDL shows the host pointer over our windows: 1 or 0
extern int VideoHostCursorShown(void);

// A press or release of the host's right button, on its way to the guest
// as a Control-click
extern void VideoRightButton(bool down);

// Host input events seen so far
extern int VideoHostInputCount(void);

// Called on the emulation thread whenever it handles an interrupt: if the
// redraw thread asked for it, what changed is put on the host now. Returns
// whether it had been asked to.
extern bool VideoHostPresentPending(void);

// The guest's gamma ramp (test channel): the table the screen is shown
// through (3 x 256 bytes: red, green, blue), or NULL while it is shown as
// it is; and the ramp scaled to percentages with no guest program.
// False: gamma handling is off.
extern const uint8 *video_gamma_ramp(void);
extern bool video_gamma_test(int r, int g, int b);

// Screen sizes (video.cpp): a host display's new size, for the guest to
// switch to (false: not possible now), and whether a size's ID is held
// back from the guest's list
extern bool video_new_display_size(int w, int h);
extern bool video_mode_held(uint32 id);

// Seamless mode. The overlay made the key window (seamless_host.cpp)
extern void VideoOverlayMakeKey(void);
// Test channel: the canvas, or one display of it, saved as a picture
// (0 when taken); a display layout in place of the host's; and a host
// display that is not there, for a guest display after the first
extern int seamless_canvas_shot(int index, const char *path);
extern void SeamlessFakeLayout(bool on, int x, int y, int w, int h, int top);
extern void seamless_set_fake_extra(int index, int on, int x, int y, int w, int h, int top);

#endif
