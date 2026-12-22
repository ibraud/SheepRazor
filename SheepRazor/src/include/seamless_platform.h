/*
 *  seamless_platform.h - Seamless window mode: what it asks of the host platform and the video driver
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  seamless_host.cpp calls these; it does not know who answers. The host
 *  platform's file (macOS: utils_macosx.mm; Windows: seamless_windows.cpp)
 *  and the SDL 3 video driver (video_sdl3.cpp) define them. Include this
 *  after sysdeps.h.
 */

#ifndef SEAMLESS_PLATFORM_H
#define SEAMLESS_PLATFORM_H

#include "sysdeps.h"

struct SDL_Window;
struct SDL_Surface;

// --- The host platform ---

// Make one of our windows what seamless mode needs of it (no shadow, on
// every Space, not in the window lists the host shows the user...)
void seamless_setup_window(SDL_Window *window);

// Let mouse events through a window (flag 1) or not (0), where the host
// has such a setting
void set_mouse_ignore(SDL_Window *window, int flag);

// How the host has 'n' of our windows stacked: rank[i] gets window i's
// place among all the host's windows, 0 the front one, less than 0 if it is
// not on screen
void seamless_window_ranks(SDL_Window **wins, int n, int *rank);

// Is the emulator the application the user is working in?
bool seamless_app_active(void);

#ifdef _WIN32
// The window's region, which decides what shows and what takes clicks there
void seamless_window_region(SDL_Window *window, SDL_Surface *shape);
#endif

// --- The SDL 3 video driver ---

// SS_FRAME_STATS: 'since' is what VideoStatsNow() gave before (video.h has
// that one too)
uint64 VideoStatsNow(void);
void VideoStatsHostWin(uint64 since, uint64 bytes);	// A host window drawn, with the bytes uploaded for it
void VideoStatsRanks(uint64 since);						// The host's window order read

// Batches of host events handled so far
int VideoHostInputCount(void);

// The overlay window takes the keyboard
void VideoOverlayMakeKey(void);

#endif
