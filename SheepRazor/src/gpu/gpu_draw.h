/*
 *  gpu_draw.h - What a triangle is drawn with: vertices and state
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
 *  Plain data, shared by everything that draws: the RAVE engine, its
 *  rasteriser (rave_soft.cpp), the GPU back end (gpu_sdl.cpp) and the
 *  guest's OpenGL. It names no way of drawing.
 */

#ifndef GPU_DRAW_H
#define GPU_DRAW_H

#include <stddef.h>
#include <stdint.h>

namespace gpu {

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

// Comparisons, in RAVE's numbering: State's z_func, alpha_func and stencil_func
enum {
	CMP_NONE, CMP_LT, CMP_EQ, CMP_LE, CMP_GT, CMP_NE, CMP_GE, CMP_ALWAYS, CMP_NEVER
};

// State::tex_op's bits and State::blend's values, as RAVE numbers them
enum { TEXOP_MODULATE = 1, TEXOP_HIGHLIGHT = 2, TEXOP_DECAL = 4 };
enum { BLEND_PREMULTIPLY = 0, BLEND_INTERPOLATE = 1, BLEND_OPENGL = 2 };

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
	uint32_t z_func = 0;				// The guest's numbering: 0 none, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	bool z_write = false;
	bool persp_z = false;			// Depth from inv_w, not z
	uint32_t blend = 0;				// 0 colours already multiplied by alpha, otherwise not
	void *texture = 0;				// From TextureNew(), or NULL
	bool filter = false;			// Linear when magnifying (and minifying unless 'sample' says)
	uint32_t tex_op = 0;				// Bit 0 scale, bit 1 highlight, bit 2 decal
	uint32_t alpha_func = 0;			// 0 none, then as z_func
	float alpha_ref = 0;

	// For OpenGL
	uint8_t src_factor = BF_RAVE, dst_factor = BF_RAVE;	// BF_ONE, BF_ZERO is no blending
	uint8_t color_mask_off = 0;		// Channels not written: 1 red, 2 green, 4 blue, 8 alpha
	uint8_t sample = 0;				// SAMPLE_ bits
	uint8_t max_level = 0;			// Highest mipmap level sampled
	bool scissor = false;			// Draw only inside this rectangle of the target
	int16_t sx = 0, sy = 0, sw = 0, sh = 0;

	// OpenGL's texture unit 1, drawn after unit 0 (see Vertex::u1). env1 is
	// the environment: 0 none, else as the shader has it (1 modulate, 2
	// replace, 3 add, 4 decal). texture1 is NULL where none is bound.
	uint8_t env1 = 0;
	void *texture1 = NULL;
	bool filter1 = false;			// As 'filter', for unit 1
	uint8_t sample1 = 0;				// As 'sample', for unit 1
	uint8_t max_level1 = 0;
	// Stencil, for OpenGL, when the target has one (TargetNew's 'stencil').
	// The test is the same as the depth test's, in z_func's numbering. The
	// reference is not masked: SO_REPLACE stores it whole, and the compare
	// mask applies to it in the comparison.
	bool stencil_test = false;
	uint8_t stencil_func = 0;			// As z_func: 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, 8 never
	uint8_t stencil_ref = 0;
	uint8_t stencil_mask = 0xff;		// Compare mask
	uint8_t stencil_write = 0xff;		// Write mask
	uint8_t stencil_fail = SO_KEEP, stencil_zfail = SO_KEEP, stencil_zpass = SO_KEEP;
};

}

#endif
