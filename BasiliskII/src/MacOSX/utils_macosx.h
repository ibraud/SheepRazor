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
#endif
#endif

void set_menu_bar_visible_osx(bool visible);

void set_current_directory();

bool MetalIsAvailable();

#endif
