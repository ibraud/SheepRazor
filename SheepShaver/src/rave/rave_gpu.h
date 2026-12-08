/*
 *  rave_gpu.h - Drawing for the RAVE engine on the host's GPU
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef RAVE_GPU_H
#define RAVE_GPU_H

namespace rave_gpu {

// One corner of a triangle, in pixels of the target. 64 bytes, and the
// layout the vertex shader reads.
struct Vertex {
	float x, y, z, inv_w;			// inv_w must be 1 where the guest gave none
	float r, g, b, a;
	float u, v;						// Both divided by w
	float kr, kg, kb;				// Scale for the texture colour
	float sr, sg, sb;				// Highlight added to it
};

struct State {
	uint32 z_func;					// The guest's numbering: 0 none, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	bool z_write;
	bool persp_z;					// Depth from inv_w, not z
	uint32 blend;					// 0 colours already multiplied by alpha, otherwise not
	void *texture;					// From TextureNew(), or NULL
	bool filter;
	uint32 tex_op;					// Bit 0 scale, bit 1 highlight, bit 2 decal
	uint32 alpha_func;				// 0 none, then as z_func
	float alpha_ref;
};

// Whether there is a GPU to draw with. False sends the engine back to its
// own rasteriser.
bool Available();
const char *DriverName();

void *TargetNew(int w, int h);
void TargetDelete(void *target);

// Pixels are 0xAARRGGBB
void *TextureNew(int w, int h, const uint32 *argb);
void TextureUpdate(void *texture, int w, int h, const uint32 *argb);
void TextureDelete(void *texture);

// Triangles: n is a multiple of three
void Draw(void *target, const State &state, const Vertex *v, int n);
void Clear(void *target, bool color, bool depth, const float *argb);
void Discard(void *target);			// Forget what was drawn since the last Finish()

// Draw what is pending and read the picture back as 0xAARRGGBB
bool Finish(void *target, uint32 *pixels);

}

#endif
