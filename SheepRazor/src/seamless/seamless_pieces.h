/*
 *  seamless_pieces.h - Seamless window mode: what a host window keeps of its guest window
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The part of seamless_host.cpp that needs no host: where a guest window's
 *  pieces are, the pixels kept of each, and the order they are stacked in.
 *  Functions of their arguments alone (seamless_pure.cpp; unit tested).
 */

#ifndef SEAMLESS_PIECES_H
#define SEAMLESS_PIECES_H

#include "seamless.h"

#include <string.h>

namespace seamless {

// --- Where ---

// The part of a guest window that is on a guest display. The host window
// is that part and no more: what lies beyond the display has no pixels
// there, and a host window reaching onto a neighbouring display can be
// given to that display by the host, which then shows only the empty part
// of it. False if no part of the window is on the display.
bool VisiblePart(const Window &gw, const Display &d, int &x, int &y, int &w, int &h);

// Two lists of displays: are they the same, and the same as the guest
// sees them (their places on the canvas, wherever they are on the host)?
struct DisplayChange { bool same, same_guest; };
DisplayChange CompareDisplays(const std::vector<Display> &now, const std::vector<Display> &before);

// The front guest window that is not a floating system window, or 0
uint32 FrontNormal(const std::vector<Window> &ws);

// Find a point on a window's title bar that the guest currently shows and
// that is clear of the boxes at its ends. A click there selects the window
// and does nothing else. 'owner' is the owner map of a canvas width x height.
bool TitlePoint(const std::vector<Window> &ws, const uint16 *owner, uint32 addr, int width, int height, int *px, int *py);

// --- Order ---

// The guest windows front to back as the host has them stacked, from the
// rank the host gives each piece (0 the front one, less than 0: not on
// screen). A window in several pieces counts once, by its front piece;
// windows not on screen keep their place in 'arranged', the order last
// arranged, behind all those that are.
std::vector<uint32> OrderByRank(const std::vector<uint32> &piece_addr, const std::vector<int> &piece_rank,
	const std::vector<uint32> &arranged);

// --- Pixels ---

// The guest frame as the pieces read it
struct FrameView {
	const uint8 *pixels;		// 32 bits per pixel
	int pitch;					// Bytes a row
	int width, height;
	bool swap;					// A pixel's bytes are A,R,G,B in memory order
	const uint8 *ramp;			// A gamma ramp to put them through: 256 values each for red, green and blue, or NULL
	const uint16 *owner;		// The owner map (see OwnerMap())
};

// A frame pixel as a host window keeps it: ARGB, opaque
static inline uint32 FramePixel(const uint8 *p, bool swap, const uint8 *ramp)
{
	uint32 v;
	memcpy(&v, p, 4);
	if (swap)
		v = __builtin_bswap32(v);
	if (ramp)
		v = ((uint32)ramp[(v >> 16) & 0xff] << 16) | ((uint32)ramp[256 + ((v >> 8) & 0xff)] << 8) | ramp[512 + (v & 0xff)];
	return v | 0xff000000;
}

// The guest draws a window it raises before we learn that the window list
// changed, and until then what it draws over a window behind is taken for
// that window's: raised again later, the window behind showed the other's
// content for a moment. So what the frame comparison writes can be taken
// back: per pixel, what was there before the first write of the last
// UNDO_TICKS frames, and when that write was (0 = none).
const uint32 UNDO_TICKS = 30;

// One piece of a guest window (the part on one display) and the pixels
// kept of it. The guest draws all its windows into one frame, so a window's
// pixels can only be read where no other guest window covers it; what was
// last seen elsewhere is kept here.
struct Piece {
	int x, y, w, h;				// The piece's bounds on the canvas
	uint16 id;					// Index + 1 of its window in the current window list (its number in the owner map)
	std::vector<uint32> pix;	// Retained pixels, ARGB, alpha 0 outside the window's shape
	int pix_w;					// Row length of pix
	std::vector<uint32> undo, undo_tick;
	Piece() : x(0), y(0), w(0), h(0), id(0), pix_w(0) {}
};

// Size the kept pixels for the piece's w x h. What was retained stays,
// aligned at the top left corner, so that a resized window does not lose
// the parts other windows cover.
void PieceResize(Piece &p);

// Bring all of a piece up to date from the frame, at tick 'tick': the
// window's shape from its region (alpha 0 outside it), the pixels the guest
// shows of it now, and for those now covered what was there before the
// window in front was drawn over them. Returns the number of pixels put
// back that way.
int PieceRefreshAll(Piece &p, const FrameView &f, const std::vector<uint8> &region, uint32 tick);

// Write where a piece has pixels into a host window's shape (0xffffffff or
// 0 a pixel, rows 'pitch' bytes apart). 'grow': one pixel more all round.
// Returns whether anything in the shape changed.
bool PieceShape(const Piece &p, uint32 *shape, int pitch, bool grow);

// Bring a piece up to date inside the rectangle rx, ry, rw, rh of the
// frame, where the guest shows it. Returns false if nothing of it is to be
// drawn again; else x0, y0 to x1, y1 (canvas coordinates) holds the pixels
// that differ from those kept before ('draw_all': every pixel of the piece
// in the rectangle).
bool PieceRefreshRect(Piece &p, const FrameView &f, int rx, int ry, int rw, int rh, uint32 tick, bool draw_all,
	int &x0, int &y0, int &x1, int &y1);

// Count the pixels a piece keeps that differ from the frame where the
// guest shows it (0 once the guest has stopped drawing)
int PieceStale(const Piece &p, const FrameView &f);

}

#endif
