/*
 *	utils_macosx.h - Mac OS X utility functions.
 *
 *  Copyright (C) 2011 Alexei Svitkine
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef UTILS_MACOSX_H
#define UTILS_MACOSX_H

#ifdef USE_SDL
#if SDL_VERSION_ATLEAST(2,0,0)
void disable_SDL2_macosx_menu_bar_keyboard_shortcuts();
bool is_fullscreen_osx(SDL_Window * window);
#endif
#if SDL_VERSION_ATLEAST(3,0,0)
// A CVPixelBufferRef in 32-bit BGRA, backed by an IOSurface; NULL if none can be made
void *frame_buffer_create_osx(int width, int height);
void *frame_buffer_lock_osx(void *buffer, int *pitch);	// The first pixel, or NULL
void frame_buffer_unlock_osx(void *buffer);
void frame_buffer_release_osx(void *buffer);
// A texture over the frame's own memory, drawn with Metal into SDL's Metal
// renderer, with no copy. 'pixels' must be page aligned and stay mapped for
// 'length' bytes (rounded up to whole pages here). guest_order: the bytes of
// a pixel are A, R, G, B (the guest's Millions); otherwise B, G, R, A.
// NULL, with the reason in why, if it cannot be made.
void *frame_direct_create_osx(void *metal_layer, void *pixels, size_t length, int width, int height, int pitch,
	bool guest_order, bool nearest, char *why, size_t why_size);
// Draw it into the rectangle x, y, w, h of the drawable (pixels, from the
// top left), with SDL's command encoder for this frame
bool frame_direct_draw_osx(void *direct, void *encoder, float x, float y, float w, float h, int out_w, int out_h);
void frame_direct_release_osx(void *direct);
bool frame_direct_set_ramp_osx(void *direct, const unsigned char *lut);
#endif
#endif

void set_menu_bar_visible_osx(bool visible);

void set_current_directory();

// Ignore and do not keep the window state macOS saves (no "reopen windows?" alert)
void disable_window_restoration();

bool MetalIsAvailable();

#endif
