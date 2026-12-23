/*
 *  seamless_host.h - Seamless window mode: one host window per guest window
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef SEAMLESS_HOST_H
#define SEAMLESS_HOST_H

#include "sysdeps.h"

struct SDL_Window;

namespace seamless {

// All of these run on the thread that owns the SDL renderers.

// Bring the host windows in line with the guest windows of the last
// Update() and copy changed pixels into them.
//   pixels, pitch   the whole guest frame, 32 bits per pixel
//   swap            true if a pixel's bytes are A,R,G,B in memory order
//   dx, dy, dw, dh  the part of the frame that changed (dw == 0: nothing)
//   px, py          host pointer in guest coordinates
//   ox, oy          host position of the guest screen's top left corner
void HostFrame(const uint8 *pixels, int pitch, int width, int height, bool swap,
               int dx, int dy, int dw, int dh, int px, int py, int ox, int oy);

// The gamma ramp HostFrame() puts the frame's pixels through from now on:
// 256 values each for red, green and blue, kept by the caller, or NULL.
void HostFrameRamp(const uint8 *rgb);

// Destroy all host windows.
void HostExit(void);

// Place every host window again at the next frame (after a display change)
void HostReplaceAll(void);

// SDL's copy of a window's shape, the size of the window. Write 0xffffffff
// where the window takes clicks, 0 elsewhere. See seamless_host.cpp.
struct SDL_Surface *HostShape(SDL_Window *win, bool solid, bool reset);
int HostShapeGeneration(SDL_Window *win);
void HostShapeCommit(SDL_Window *win);

// Let clicks pass through one of our SDL windows to whatever is behind it,
// or not. Call on every tick.
void HostClickThrough(SDL_Window *win, bool through);

// A host window got the keyboard focus (any thread). 'id' is its SDL window ID.
void HostFocusGained(uint32 id);

// For tests: write what the overlay of a display after the first shows to
// a PPM file. Returns the number of pixels it shows, -1 if there is none.
int HostOverlayShot(int display, const char *path);

// For tests: what the host windows show, one "WxH N mean R G B max R G B"
// for each (N pixels inside its shape), into buf. Returns buf.
const char *HostPixelReport(char *buf, int size);

// For tests: the host windows kept, front to back as the emulator believes
// the host has them, into buf: "ok N" and for each " | ADDR DISPLAY X Y W H
// STATE": the guest window's record, the display its piece is on (1 the
// main one), the piece's place on the host and its size, and "shown" (on
// the host's screen), "held" (kept back: desktop mode, a program with the
// whole screen, or the test switch "space") or "new" (not drawn yet).
// Returns buf.
const char *HostWindowReport(char *buf, int size);

// Number of host windows, for tests.
int HostWindowCount(void);

// For tests (any thread): at the next HostFrame(), look at every host
// window. Returns the number of pixels it keeps that differ from the frame
// where the guest shows the window: 0 once the guest has stopped drawing;
// -1 if no frame came. out[0] gets the number of host windows, out[1] the
// pixels its texture draws that differ from those it keeps (0 at any
// time), out[2] the windows whose drawing could not be read back at their
// own size (a display with more than one pixel to a point).
int HostPixelCheck(int out[3]);

}

#endif
