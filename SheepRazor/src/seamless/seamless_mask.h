/*
 *  seamless_mask.h - Seamless window mode: what the mask is built from
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Functions of their arguments alone (seamless_pure.cpp; unit tested).
 */

#ifndef SEAMLESS_MASK_H
#define SEAMLESS_MASK_H

#include "seamless.h"
#include "seamless_guest.h"

namespace seamless {

// What the guest shows outside its desktop, on a canvas of width x height
struct MaskScene {
	int width, height;
	const std::vector<Window> *windows;		// Front to back, in canvas coordinates
	const std::vector<MenuRect> *menus;		// Open menus, in canvas coordinates
	int mbar_height;						// Rows of the menu bar
	const Display *main;					// The display that has the menu bar; NULL: the canvas is that display
	bool per_window;						// Windows are left out of the mask (each has a host window)
	bool show_desktop;						// Everything is shown
};

// Work out the base mask (one byte a pixel, 0xff where the guest shows a
// window, the menu bar or a menu) and the owner map (for every pixel the
// 1-based index of the window showing there, 0 none). Both hold width x
// height entries.
void BuildBaseMask(const MaskScene &scene, uint8 *base, uint16 *owner);

// A number that changes when anything the base mask is built from does
uint32 SceneSignature(const std::vector<Window> &windows, const std::vector<MenuRect> &menus,
	int mbar_height, const std::vector<Display> &displays);

// Guest global coordinates to canvas coordinates, whose origin is at
// origin_x, origin_y
void ToCanvas(std::vector<Window> &windows, int origin_x, int origin_y);
void ToCanvas(std::vector<MenuRect> &menus, int origin_x, int origin_y);

// The part of a rectangle on a canvas of width x height, as x0, y0 (in)
// to x1, y1 (out). False if there is none.
bool ClipToCanvas(const Rect &r, int width, int height, int &x0, int &y0, int &x1, int &y1);

}

#endif
