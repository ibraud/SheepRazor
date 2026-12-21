/*
 *  rave_gpu.h - Drawing for the RAVE engine on the host's GPU
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef RAVE_GPU_H
#define RAVE_GPU_H

namespace rave_gpu {

// One corner of a triangle, in pixels of the target. 80 bytes, and the
// layout the vertex shader reads.
struct Vertex {
	float x, y, z, inv_w;			// inv_w must be 1 where the guest gave none
	float r, g, b, a;
	float u, v;						// Both divided by w
	float kr, kg, kb;				// Scale for the texture colour
	float sr, sg, sb;				// Highlight added to it
	float rq = 0;					// OpenGL: 1/q where inv_w has q in it, else 0 (see rave.vert.hlsl)
	// OpenGL's texture unit 1, not divided by q: u1 = s/w, v1 = t/w and
	// g1 = q/w, all three interpolated without perspective, so that the
	// shader's u1/g1 is s/q at each pixel. Unused unless State::env1 is set.
	float u1 = 0, v1 = 0, g1 = 0;
};

// Blend factors, for OpenGL's arbitrary ones
enum {
	BF_RAVE,						// None given: RAVE's blending, as 'blend' says
	BF_ZERO, BF_ONE, BF_SRC_COLOR, BF_ONE_MINUS_SRC_COLOR, BF_DST_COLOR, BF_ONE_MINUS_DST_COLOR,
	BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, BF_DST_ALPHA, BF_ONE_MINUS_DST_ALPHA,
	BF_SRC_ALPHA_SATURATE = 13
};

// How a texture is sampled, beyond 'filter'. Zero is RAVE's way: 'filter'
// for both minifying and magnifying, one level, repeating.
enum {
	SAMPLE_GIVEN = 0x80,			// The bits below apply
	SAMPLE_MIN_LINEAR = 0x01,
	SAMPLE_MIP_NEAREST = 0x02, SAMPLE_MIP_LINEAR = 0x04,
	SAMPLE_CLAMP_S = 0x08, SAMPLE_CLAMP_T = 0x10
};

// Stencil operations, for OpenGL: what the stencil value becomes
enum {
	SO_KEEP, SO_ZERO, SO_REPLACE, SO_INCR, SO_DECR, SO_INVERT
};

// Everything zero is RAVE's defaults for what it does not set
struct State {
	uint32 z_func = 0;				// The guest's numbering: 0 none, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	bool z_write = false;
	bool persp_z = false;			// Depth from inv_w, not z
	uint32 blend = 0;				// 0 colours already multiplied by alpha, otherwise not
	void *texture = 0;				// From TextureNew(), or NULL
	bool filter = false;			// Linear when magnifying (and minifying unless 'sample' says)
	uint32 tex_op = 0;				// Bit 0 scale, bit 1 highlight, bit 2 decal
	uint32 alpha_func = 0;			// 0 none, then as z_func
	float alpha_ref = 0;

	// For OpenGL
	uint8 src_factor = BF_RAVE, dst_factor = BF_RAVE;	// BF_ONE, BF_ZERO is no blending
	uint8 color_mask_off = 0;		// Channels not written: 1 red, 2 green, 4 blue, 8 alpha
	uint8 sample = 0;				// SAMPLE_ bits
	uint8 max_level = 0;			// Highest mipmap level sampled
	bool scissor = false;			// Draw only inside this rectangle of the target
	int16 sx = 0, sy = 0, sw = 0, sh = 0;

	// OpenGL's texture unit 1, drawn after unit 0 (see Vertex::u1). env1 is
	// the environment: 0 none, else as the shader has it (1 modulate, 2
	// replace, 3 add, 4 decal). texture1 is NULL where none is bound.
	uint8 env1 = 0;
	void *texture1 = NULL;
	bool filter1 = false;			// As 'filter', for unit 1
	uint8 sample1 = 0;				// As 'sample', for unit 1
	uint8 max_level1 = 0;
	// Stencil, for OpenGL, when the target has one (TargetNew's 'stencil').
	// The test is the same as the depth test's, in z_func's numbering. The
	// reference is not masked: SO_REPLACE stores it whole, and the compare
	// mask applies to it in the comparison.
	bool stencil_test = false;
	uint8 stencil_func = 0;			// As z_func: 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	uint8 stencil_ref = 0;
	uint8 stencil_mask = 0xff;		// Compare mask
	uint8 stencil_write = 0xff;		// Write mask
	uint8 stencil_fail = SO_KEEP, stencil_zfail = SO_KEEP, stencil_zpass = SO_KEEP;
};

// Whether there is a GPU to draw with. False sends the engine back to its
// own rasteriser.
bool Available();
const char *DriverName();

// With 'stencil', the target has an 8-bit stencil buffer if the device
// can make a depth-stencil texture of that format; TargetHasStencil()
// says which it got.
void *TargetNew(int w, int h, bool stencil = false);
bool TargetHasStencil(void *target);
void TargetDelete(void *target);

// Pixels are 0xAARRGGBB
void *TextureNew(int w, int h, const uint32 *argb);
void TextureUpdate(void *texture, int w, int h, const uint32 *argb);
void TextureDelete(void *texture);

// A texture with room for mipmaps, its contents undefined until updated,
// and an update of part of one level. An update waits for the drawing
// that uses the texture's old contents.
void *TextureNewLevels(int w, int h, int levels);
void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb);

// How many texture units the GPU path draws: 2, or 1 where the shaders
// built into the executable have no second sampler (see RAVE_SHADERS_DXIL_UNITS)
int TextureUnits();

// Triangles: n is a multiple of three
void Draw(void *target, const State &state, const Vertex *v, int n);
// The whole target; colour is a r g b, depth goes to 1, stencil to
// 'stencil_value' (only if the target has one)
void Clear(void *target, bool color, bool depth, const float *argb, bool stencil = false, uint8 stencil_value = 0);
void Discard(void *target);			// Forget what was drawn since the last Finish()

// Draw what is pending and read the picture back as 0xAARRGGBB
bool Finish(void *target, uint32 *pixels);

// Draw what is pending and send for the picture, without waiting for it.
// The next Finish() waits for it and returns it, if nothing was drawn or
// cleared since; anything else that sends work to the GPU for the target
// waits for it first.
bool FinishLater(void *target);

// As Finish(), without the copy: the picture where the GPU left it, w * h
// words of 0xAARRGGBB, to be read until FinishUnmap(). NULL where that is
// not to be had (a host of the other byte order, a failure): use Finish().
const uint32 *FinishMap(void *target);
void FinishUnmap(void *target);

}

#endif
