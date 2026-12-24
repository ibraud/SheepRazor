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

// What a vertex has besides, for the draws that need it: Draw()'s 'more',
// one for each Vertex. Without it every vertex has zeros here. 32 bytes,
// and the layout the vertex shader reads.
struct VertexMore {
	// OpenGL's third texture coordinate, for 3D textures. r is unit 0's,
	// divided by w as u and v are; r1 is unit 1's, as u1 and v1 are.
	float r = 0, r1 = 0;
	// OpenGL's secondary colour, added to the colour once both texture
	// units are done with it
	float sum_r = 0, sum_g = 0, sum_b = 0;
	// How far under 1 the sum stops. OpenGL clamps the sum before the fog,
	// and the fog is in the colours already (see Vertex's kd and ks): this
	// is what a colour of 1 loses to the fog, (1 - f)(1 - the fog colour).
	float less_r = 0, less_g = 0, less_b = 0;
};

// What goes with each vertex of a triangle drawn by coverage (DrawCovered):
// OpenGL's antialiased points, lines and polygons. Each fragment's alpha is
// multiplied by the part of its pixel that the shape covers, which the
// shader works out from these. As large as a Vertex: the two go to the GPU
// side by side.
//
// A shape with straight edges (m[0] >= -1), up to four of them: d holds the
// fragment's distance inside each edge, in pixels, negative outside. It is
// interpolated across the triangle. m is the same at all three vertices: for
// each edge the direction of its normal, pointing inside, as an angle from
// 0 to 2 pi in the target's pixels (x right, y down), or -1 for no edge.
// The fragment's part is the area of its pixel's square inside all the
// edges. A fragment of a pixel the shape has no part of is dropped.
//
// A disc (m[0] == COVER_DISC): d[0] and d[1] are the fragment's place from
// the centre, in pixels, and d[2] is the radius.
//
// 'more' is the vertex's VertexMore: a covered draw has no second buffer.
struct Cover {
	float d[4] = {0, 0, 0, 0};
	float m[4] = {-1, -1, -1, -1};
	VertexMore more;
	float unused[4] = {};
};
const float COVER_NO_EDGE = -1, COVER_DISC = -2;

// Comparisons, in RAVE's numbering: State's z_func, alpha_func and stencil_func
enum {
	CMP_NONE, CMP_LT, CMP_EQ, CMP_LE, CMP_GT, CMP_NE, CMP_GE, CMP_ALWAYS, CMP_NEVER
};

// State::tex_op's bits and State::blend's values, as RAVE numbers them
enum {
	TEXOP_MODULATE = 1, TEXOP_HIGHLIGHT = 2, TEXOP_DECAL = 4,
	// OpenGL's texture environments beyond those three (see rave.frag.hlsl)
	TEXOP_BLEND = 8,				// The colour goes towards State::env_color by the texture's colour
	TEXOP_ALPHA_ADD = 16,			// Alpha is the sum of the two, not the product
	TEXOP_ALPHA_BLEND = 32,			// Alpha goes towards env_color's by the texture's alpha
	// Both units' environments are combiners (State::combine and combine1,
	// see Combine below), and of the bits above only two count, with another
	// meaning: once both units are done the colour is scaled by the
	// vertices' kd (bit 0) and their ks is added to it (bit 1), which is
	// OpenGL's fog. Only where Combiners() is true.
	TEXOP_COMBINE = 64
};
enum { BLEND_PREMULTIPLY = 0, BLEND_INTERPOLATE = 1, BLEND_OPENGL = 2 };

// Blend factors, for OpenGL's arbitrary ones
enum {
	BF_RAVE,						// None given: RAVE's blending, as 'blend' says
	BF_ZERO, BF_ONE, BF_SRC_COLOR, BF_ONE_MINUS_SRC_COLOR, BF_DST_COLOR, BF_ONE_MINUS_DST_COLOR,
	BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, BF_DST_ALPHA, BF_ONE_MINUS_DST_ALPHA,
	// State::blend_constant, and one minus it: its colour for the colour
	// channels and its alpha for alpha
	BF_CONSTANT, BF_ONE_MINUS_CONSTANT,
	BF_SRC_ALPHA_SATURATE = 13
};

// How source and destination are put together once the factors have
// scaled them (OpenGL's glBlendEquation). BO_MIN and BO_MAX take no factors.
enum { BO_ADD, BO_SUBTRACT, BO_REVERSE_SUBTRACT, BO_MIN, BO_MAX };

// What the fragment's colour is when it reaches blending: as drawn, one
// minus that, or one. With blend factors these make those of OpenGL's
// logic ops that need no bit of the fragment's colour or none of the
// target's.
enum { SRC_DRAWN, SRC_INVERTED, SRC_ONE };

// State::logic_op: OpenGL's logic ops, in its order (GL_CLEAR to GL_SET).
// The fragment's colour and the target's are put together bit by bit, as
// the 8-bit numbers the target keeps, and nothing is blended.
enum {
	LOGIC_NONE, LOGIC_CLEAR, LOGIC_AND, LOGIC_AND_REVERSE, LOGIC_COPY, LOGIC_AND_INVERTED, LOGIC_NOOP, LOGIC_XOR,
	LOGIC_OR, LOGIC_NOR, LOGIC_EQUIV, LOGIC_INVERT, LOGIC_OR_REVERSE, LOGIC_COPY_INVERTED, LOGIC_OR_INVERTED,
	LOGIC_NAND, LOGIC_SET
};
// Whether a logic op's result depends on what the target holds
inline bool logic_reads_target(unsigned op)
{
	return op != LOGIC_NONE && op != LOGIC_CLEAR && op != LOGIC_COPY && op != LOGIC_COPY_INVERTED && op != LOGIC_SET;
}

// State::env1's values: how unit 1's texture t changes the colour c that
// unit 0 left (e is State::env_color1)
enum {
	ENV1_NONE, ENV1_MODULATE, ENV1_REPLACE, ENV1_ADD, ENV1_DECAL,
	ENV1_BLEND,						// c.rgb towards e.rgb by t.rgb; alpha c.a * t.a
	ENV1_REPLACE_RGB,				// t.rgb, c.a
	ENV1_REPLACE_ALPHA,				// c.rgb, t.a
	ENV1_ADD_ALL,					// c + t, alpha too
	ENV1_BLEND_ALL,					// c towards e by t, alpha too
	ENV1_COMBINE					// As State::combine1 says; with TEXOP_COMBINE, and only with it
};

// A combiner: the texture environment of a unit as GL_EXT_texture_env_combine,
// GL_ARB_texture_env_combine and the two texture_env_dot3 extensions have
// it. The colour and the alpha are each made by a function of up to three
// arguments; each argument is a source seen through an operand. The result
// is multiplied by a scale and kept between 0 and 1. OpenGL's older
// environments are all combiners too (see gl_draw.cpp).
enum {								// The functions, of arguments a0, a1 and a2
	CF_REPLACE,						// a0
	CF_MODULATE,					// a0 * a1
	CF_ADD,							// a0 + a1
	CF_ADD_SIGNED,					// a0 + a1 - 0.5
	CF_INTERPOLATE,					// a0 * a2 + a1 * (1 - a2)
	CF_SUBTRACT,					// a0 - a1
	// Colour only. 4 * the dot product of a0 - 0.5 and a1 - 0.5, in red,
	// green and blue; CF_DOT3_RGBA puts it in alpha too, scaled as the
	// colour is, and the alpha function then counts for nothing.
	CF_DOT3_RGB, CF_DOT3_RGBA
};
enum {								// The sources
	CS_TEXTURE,						// The unit's own texture, or the other unit's (COMBINE_OTHER_RGB, COMBINE_OTHER_ALPHA)
	CS_CONSTANT,					// The unit's environment colour (State::env_color, env_color1)
	CS_PRIMARY,						// The fragment's colour before any texture
	CS_PREVIOUS						// What the unit before left; for unit 0, the fragment's colour
};
enum {								// The operands of a colour argument: the source's
	CO_COLOR, CO_ONE_MINUS_COLOR,	// colour, or one minus it
	CO_ALPHA, CO_ONE_MINUS_ALPHA	// alpha in all three, or one minus it
};
// Combine::rgb: set where the unit's texture has no colour of its own (an
// alpha texture), so that CS_TEXTURE's colour is black whatever the texels hold
const uint32_t COMBINE_NO_COLOR = 0x8000;
// The other unit's texture as a source (OpenGL's ARB_texture_env_crossbar).
// Combine::rgb, shifted left by the argument's number: that argument's
// CS_TEXTURE is the other unit's texture, not the unit's own. Both units
// have a texture then.
const uint32_t COMBINE_OTHER_RGB = 0x10000;
// Combine::rgb: the other unit's texture has no colour of its own
const uint32_t COMBINE_OTHER_NO_COLOR = 0x80000;
// Combine::alpha, shifted left by the argument's number: the same for
// that argument's alpha
const uint16_t COMBINE_OTHER_ALPHA = 0x1000;
struct Combine {
	// The function in the low three bits; above it the three arguments,
	// four bits each for the colour (source, operand << 2) and three for
	// alpha (source, 4 for one minus the alpha). See combine_rgb(), combine_alpha().
	// Above those, the bits named above.
	uint32_t rgb = 0;
	uint16_t alpha = 0;
	uint8_t rgb_scale = 1, alpha_scale = 1;		// 1, 2 or 4
};
inline bool operator==(const Combine &a, const Combine &b)
{
	return a.rgb == b.rgb && a.alpha == b.alpha && a.rgb_scale == b.rgb_scale && a.alpha_scale == b.alpha_scale;
}
inline uint16_t combine_arg(unsigned source, unsigned operand) { return (uint16_t)(source | operand << 2); }
inline uint16_t combine_rgb(unsigned function, unsigned a0, unsigned a1 = 0, unsigned a2 = 0)
{
	return (uint16_t)(function | a0 << 3 | a1 << 7 | a2 << 11);
}
// An alpha argument: 'operand' is 0 for the source's alpha and 1 for one minus it
inline uint16_t combine_alpha(unsigned function, unsigned a0, unsigned a1 = 0, unsigned a2 = 0)
{
	return (uint16_t)(function | a0 << 3 | a1 << 6 | a2 << 9);
}

// How a texture is sampled, beyond 'filter'. Zero is RAVE's way: 'filter'
// for both minifying and magnifying, one level, repeating.
enum {
	SAMPLE_GIVEN = 0x80,			// The bits below apply
	SAMPLE_MIN_LINEAR = 0x01,
	SAMPLE_MIP_NEAREST = 0x02, SAMPLE_MIP_LINEAR = 0x04,
	SAMPLE_CLAMP_S = 0x08, SAMPLE_CLAMP_T = 0x10,
	SAMPLE_CLAMP_R = 0x20			// Of a 3D texture
};

// State::hand and hand1: the unit's texture is sampled by hand, texel by
// texel in the shader, as OpenGL has it where the GPU's samplers do not:
// GL_CLAMP that reaches the border under a linear filter, textures with
// border texels, and a base level other than level 0 of the GPU's texture
// (a sampler judges magnifying against its level 0). 'filter', 'sample' and
// 'max_level' say how, as ever. A 3D texture (State::volume) the same.
enum {
	HAND_BORDER_S = 1, HAND_BORDER_T = 2,	// Past the edge on that axis is the border, not the edge's texel again
	// The border is texels, not one colour. The texture is then not a
	// pyramid but one image: each level with its border round it, the
	// levels side by side from the left (see hand_atlas_x)
	HAND_TEXELS = 4,
	HAND_1D = 8,						// One row: t does not count, and the border is at the two ends only
	HAND_ON = 16,						// By hand, though no bit above asks for it
	HAND_BORDER_R = 32					// As HAND_BORDER_S, for a 3D texture's third axis
};

// The image of a HAND_TEXELS texture whose level 0 is w by h inside its
// border: where a level starts in it, and its size
inline int hand_atlas_x(int w, int level)
{
	int x = 0;
	for (int k = 0; k < level; k++)
		x += ((w >> k) > 1 ? (w >> k) : 1) + 2;
	return x;
}
// The same for a 3D texture of 'levels' levels: they lie side by side along
// x as a 2D texture's do, each with its border on all six sides
inline void hand_atlas_size_3d(int w, int h, int d, int &aw, int &ah, int &ad)
{
	const int most = w > h ? (w > d ? w : d) : (h > d ? h : d);
	int levels = 1;
	while ((most >> levels) > 0)
		levels++;
	aw = hand_atlas_x(w, levels);
	ah = h + 2;
	ad = d + 2;
}
inline void hand_atlas_size(int w, int h, bool one_d, int &aw, int &ah)
{
	int levels = 1;
	while (((w > h ? w : h) >> levels) > 0)
		levels++;
	aw = hand_atlas_x(w, levels);
	ah = one_d ? 1 : h + 2;
}

// State::image_mode: a picture laid over the target's pixels, not over the
// triangles, which only say where it is drawn. For OpenGL's polygon stipple
// and the pixels of glBitmap and glDrawPixels.
enum {
	IMAGE_MASK = 1,			// Fragments only where the picture's alpha is set; nothing else of it counts
	// The picture's colour is the fragment's, in place of the vertices'
	// colour, colour scale and highlight (which must be white, one and
	// nothing). The four bits below say what the vertices would have done:
	IMAGE_COLOR = 2,
	IMAGE_REPEAT = 4,		// The picture repeats over the target; else its edge pixels go on
	IMAGE_KD = 8,			// The colour scale is the colour too (see Vertex::kr)
	IMAGE_KS = 16,			// The highlight is the colour too
	IMAGE_ALPHA_ONE = 32,	// The alpha is one
	IMAGE_FOG = 64			// image_fog applies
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
	// the environment, an ENV1_ value. texture1 is NULL where none is bound.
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

	// More of OpenGL's. Everything zero draws as before there was any of it.
	uint8_t blend_op = BO_ADD;			// With src_factor and dst_factor
	uint8_t src_mode = SRC_DRAWN;
	float lod_bias = 0, lod_bias1 = 0;	// Added to the mipmap level of unit 0 and unit 1
	// The texture environment colours of unit 0 and unit 1, r g b a: read
	// only where tex_op or env1 blends, or a combiner's source is CS_CONSTANT
	float env_color[4] = {0, 0, 0, 0}, env_color1[4] = {0, 0, 0, 0};
	// The combiners of unit 0 and unit 1: read only with TEXOP_COMBINE, and
	// each only where its unit has a texture
	Combine combine, combine1;
	// What BF_CONSTANT and BF_ONE_MINUS_CONSTANT stand for, r g b a; not
	// read unless a factor is one of them
	float blend_constant[4] = {0, 0, 0, 0};

	// 'texture' (volume) or 'texture1' (volume1) is a 3D texture, from
	// TextureNew3D(): sampled at u, v and VertexMore's r
	bool volume = false, volume1 = false;
	// The mipmap level is kept between these, for unit 0 and unit 1 (and
	// never above max_level): OpenGL 1.2's level of detail clamps
	float min_lod = 0, max_lod = 1000, min_lod1 = 0, max_lod1 = 1000;

	uint8_t logic_op = LOGIC_NONE;		// A LOGIC_ value; the blend factors are then one and zero
	bool cover = false;					// Drawn by coverage: DrawCovered() sets it, nothing else need
	// Sampling by hand, for unit 0 and unit 1: HAND_ bits, the size of the
	// base level (inside its border; tex_d for a 3D texture) and, without
	// HAND_TEXELS, the border's colour as a texel of the texture would be
	// (r g b a). hand_base is the level of the texture that is the base
	// level: the level of detail is counted from it, and so are max_level,
	// min_lod and max_lod's levels, which stay the texture's own numbers. A
	// HAND_TEXELS image starts at the base level.
	uint8_t hand = 0, hand1 = 0;
	uint8_t hand_base = 0, hand_base1 = 0;
	uint16_t tex_w = 0, tex_h = 0, tex_w1 = 0, tex_h1 = 0, tex_d = 0, tex_d1 = 0;
	float border_color[4] = {0, 0, 0, 0}, border_color1[4] = {0, 0, 0, 0};
	// The picture over the pixels (a texture), unless image_mode is 0. It is
	// sampled at the nearest pixel. image_rect: its (0, 0) is at the target
	// pixel position [0], [1] (y down from the top), and one target pixel on
	// is [2], [3] of its width and height on. image_fog: for IMAGE_FOG, one
	// minus the fog factor times the fog colour, and the fog factor.
	void *image = NULL;
	uint8_t image_mode = 0;
	float image_rect[4] = {0, 0, 0, 0};
	float image_fog[4] = {0, 0, 0, 1};
};

}

#endif
