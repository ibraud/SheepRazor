/*
 *  rave_renderer.h - What draws a RAVE draw context's picture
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
 *  The engine (rave.cpp) draws through this interface and does not know
 *  what is behind it. There are two renderers: the rasteriser in
 *  rave_soft.cpp, and the host's GPU (gpu_sdl.cpp) behind an adapter in
 *  rave_renderer.cpp, which is also where one of them is chosen.
 */

#ifndef RAVE_RENDERER_H
#define RAVE_RENDERER_H

#include "sysdeps.h"
#include "../gpu/gpu_draw.h"

#include <string>
#include <vector>

namespace rave {

typedef gpu::Vertex Vertex;
typedef gpu::State State;

// A texture or bitmap, as the engine keeps it
struct Picture {
	int w, h;
	bool has_alpha;					// Some pixel's alpha is not 255
	std::vector<uint32> argb;		// Host order, 0xAARRGGBB, w * h
	void *gpu;						// The same picture on the GPU, or NULL: PictureNew() and the two below keep it
};

// Draws one context's picture: w by h words of 0xAARRGGBB that the engine
// owns, and that hold the picture whenever Finish() has returned true.
class Renderer {
public:
	virtual ~Renderer() {}

	// One triangle, in pixels of the picture. state.texture is a const
	// Picture *, or NULL; of the state, only what RAVE sets is looked at.
	// Without has_w the corners' inv_w holds nothing and counts as 1: the
	// guest need not set it for triangles that have neither a texture nor
	// depth from 1/w.
	virtual void Triangle(const State &state, const Vertex &v0, const Vertex &v1, const Vertex &v2, bool has_w) = 0;

	// A picture's pixels whose alpha is a half or more, its top left at
	// (x, y), whatever the depth there
	virtual void Bitmap(const Picture &picture, int x, int y) = 0;

	virtual void ClearColor(const float *argb) = 0;		// a r g b, each 0 to 1
	virtual void ClearDepth() = 0;						// To the farthest
	virtual void Discard() = 0;		// Forget what was drawn since the last Finish(), where it is not yet in the picture
	virtual bool Finish() = 0;		// Bring the picture up to date; false if it could not be
};

// A renderer for a picture of w by h at 'pixels': on the GPU where there
// is one to draw with, else the rasteriser. clip, if not NULL, is w * h
// bytes, zero for the pixels that are never drawn; both outlive the
// renderer. drawn_by gets what RAVE_LOG says of the choice. Delete it when done.
Renderer *NewRenderer(int w, int h, uint32 *pixels, const uint8 *clip, std::string *drawn_by);

// A picture's life, for renderers that keep a copy of their own: after it
// is made, after its pixels (and perhaps its size) changed, and before it goes
void PictureNew(Picture &picture);
void PictureChanged(Picture &picture, bool same_size);
void PictureDelete(Picture &picture);

}

#endif
