/*
 *  gl_draw.cpp - The OpenGL state as the GPU draws with it, glClear, and the draw itself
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
 *  Where the state machine meets the GPU: the attributes become the
 *  engine's State, and the triangles of gl_primitive.cpp are drawn.
 */

#include "gl_tex12.h"
#include "gl_guest.h"
#include "gl_log.h"
#include "gl_primitive.h"

namespace gl {

// --- Drawing state ---

static uint32 blend_factor(uint32 f)
{
	switch (f) {
	case GL_ZERO: return gpu::BF_ZERO;
	case GL_ONE: return gpu::BF_ONE;
	case GL_SRC_COLOR: return gpu::BF_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return gpu::BF_ONE_MINUS_SRC_COLOR;
	case GL_SRC_ALPHA: return gpu::BF_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return gpu::BF_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return gpu::BF_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return gpu::BF_ONE_MINUS_DST_ALPHA;
	case GL_DST_COLOR: return gpu::BF_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return gpu::BF_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA_SATURATE: return gpu::BF_SRC_ALPHA_SATURATE;
	case GL_CONSTANT_COLOR_EXT: case GL_CONSTANT_ALPHA_EXT: return gpu::BF_CONSTANT;
	case GL_ONE_MINUS_CONSTANT_COLOR_EXT: case GL_ONE_MINUS_CONSTANT_ALPHA_EXT: return gpu::BF_ONE_MINUS_CONSTANT;
	}
	return gpu::BF_ONE;
}

// The constant blend factors (EXT_blend_color, and 4.1.6 with the imaging
// subset). The GPU has one constant: its colour scales the colour channels
// and its alpha the alpha channel. So GL_CONSTANT_COLOR is the blend colour
// as the constant, and GL_CONSTANT_ALPHA its alpha in all four places.
inline bool constant_color(uint32 f) { return f == GL_CONSTANT_COLOR_EXT || f == GL_ONE_MINUS_CONSTANT_COLOR_EXT; }
inline bool constant_alpha(uint32 f) { return f == GL_CONSTANT_ALPHA_EXT || f == GL_ONE_MINUS_CONSTANT_ALPHA_EXT; }

static void blend_constant(const Attribs &a, bool alpha, gpu::State &s)
{
	for (int i = 0; i < 4; i++)
		s.blend_constant[i] = a.blend_color[alpha ? 3 : i];
}

// Whether a logic op takes the place of blending: GL_COLOR_LOGIC_OP is on
// (OpenGL 1.1), or blending is on with EXT_blend_logic_op's equation
static inline bool logic_on(const Attribs &a)
{
	return a.logic_op_on || (a.blend && a.blend_equation == GL_LOGIC_OP);
}

// Whether the two factors need two different constants: one the colour,
// the other the alpha, and the colour not a grey of the alpha's value
static bool two_constants(const Attribs &a)
{
	if (!a.blend || logic_on(a) || a.blend_equation == GL_MIN_EXT || a.blend_equation == GL_MAX_EXT)
		return false;
	if (!((constant_color(a.blend_src) && constant_alpha(a.blend_dst))
			|| (constant_alpha(a.blend_src) && constant_color(a.blend_dst))))
		return false;
	const float *k = a.blend_color;
	return k[0] != k[3] || k[1] != k[3] || k[2] != k[3];
}

// OpenGL's comparison functions in the engine's numbering
static uint32 compare_func(uint32 f)
{
	if (f == GL_NEVER)
		return 8;
	if (f > GL_NEVER && f <= GL_ALWAYS)
		return f - GL_NEVER;
	return 7;
}

// glStencilOp's operations in the engine's numbering, or -1 for one that
// OpenGL 1.1 does not have
int stencil_op(uint32 o)
{
	switch (o) {
	case GL_KEEP: return gpu::SO_KEEP;
	case GL_ZERO: return gpu::SO_ZERO;
	case GL_REPLACE: return gpu::SO_REPLACE;
	case GL_INCR: return gpu::SO_INCR;
	case GL_DECR: return gpu::SO_DECR;
	case GL_INVERT: return gpu::SO_INVERT;
	}
	return -1;
}

// The rectangle drawing is confined to, in the target's pixels (y down)
void set_scissor(Context *c, gpu::State &s, bool viewport)
{
	int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h;		// OpenGL's way up
	if (viewport) {
		x0 = c->a.viewport[0]; y0 = c->a.viewport[1];
		x1 = x0 + c->a.viewport[2]; y1 = y0 + c->a.viewport[3];
	}
	if (c->a.scissor_test) {
		const int *b = c->a.scissor_box;
		if (b[0] > x0) x0 = b[0];
		if (b[1] > y0) y0 = b[1];
		if (b[0] + b[2] < x1) x1 = b[0] + b[2];
		if (b[1] + b[3] < y1) y1 = b[1] + b[3];
	}
	if (x1 < x0) x1 = x0;
	if (y1 < y0) y1 = y0;
	s.scissor = true;
	s.sx = x0;
	s.sy = c->h - y1;
	s.sw = x1 - x0;
	s.sh = y1 - y0;
}

// The texture a unit samples: its texture if the unit is enabled and the
// texture is complete (3.8.7, and OpenGL 1.2.1's 3.8.10): it has its base
// level (level 0 unless GL_TEXTURE_BASE_LEVEL says another) and, where
// the filter to make it smaller is a mipmap one, every level from there
// down to 1 by 1 or to GL_TEXTURE_MAX_LEVEL. A unit whose texture is not
// complete is as good as off.
//
// GL_DECAL on a texture with no colour of its own (any base format but
// GL_RGB and GL_RGBA) leaves the fragment as it was: the unit draws
// nothing. OpenGL 1.1 leaves that undefined; it is what Apple's does.
//
// unit_valid_texture() is the texture of a unit that is on, if it is
// complete, whatever its environment; unit_texture() the texture that the
// unit draws with.
static const Texture *unit_valid_texture(Context *c, int u)
{
	const TexUnit &t = c->a.tu[u];
	// The 3D texture where it is enabled, whatever else is (OpenGL 1.2.1,
	// 3.8.11); one that is not complete leaves the unit off
	if (t.texture_3d) {
		Texture *v = find_texture_3d(c, t.bound_3d);
		if (!v || !volume_ready(c, *v)) {
			if (!gpu::Volumes())
				Missing("3D textures (this build's Direct3D shaders are older)");
			return NULL;
		}
		return v;
	}
	// The 2D texture where both are enabled
	if (!t.texture_2d && !t.texture_1d)
		return NULL;
	const Texture *x = t.texture_2d ? find_texture(c, t.bound_2d) : find_texture_1d(c, t.bound_1d);
	if (!x || !x->gpu || x->base_level < 0 || x->base_level >= MAX_LEVELS || !(x->defined & (1u << x->base_level)))
		return NULL;
	if (x->min_filter != GL_NEAREST && x->min_filter != GL_LINEAR) {
		const int top = x->max_level < x->levels - 1 ? x->max_level : x->levels - 1;
		if (top < x->base_level || (~x->defined & ((2u << top) - 1) & ~((1u << x->base_level) - 1)))
			return NULL;
	}
	return x;
}

static const Texture *unit_texture(Context *c, int u)
{
	const Texture *t = unit_valid_texture(c, u);
	if (t && c->a.tu[u].env_mode == GL_DECAL && t->base != GL_RGB && t->base != GL_RGBA)
		return NULL;
	return t;
}

// How a texture is sampled, in the engine's terms
static void sampling(const Texture *t, uint8 &sample, bool &filter, uint8 &max_level, float &min_lod, float &max_lod)
{
	const bool mip = t->min_filter != GL_NEAREST && t->min_filter != GL_LINEAR;
	// The levels drawn, as the GPU texture numbers them: from the base
	// level to the last one there is, GL_TEXTURE_MAX_LEVEL at most (OpenGL
	// 1.2.1, 3.8.3 and 3.8.5). A 3D texture's GPU texture starts at its
	// base level and ends at its last (gl_texture3d.cpp); a 1D or 2D one
	// holds every level from 0, and the sampler keeps to those drawn.
	const bool whole = t->target != GL_TEXTURE_3D;
	const int base = whole ? t->base_level : 0;
	int levels = base;
	if (mip) {
		const int top = whole && t->max_level < t->levels - 1 ? t->max_level : t->levels - 1;
		while (levels < top && (t->defined & (2u << levels)))
			levels++;
	}
	filter = t->mag_filter == GL_LINEAR;
	sample = gpu::SAMPLE_GIVEN;
	if (t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= gpu::SAMPLE_MIN_LINEAR;
	if (t->min_filter == GL_NEAREST_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_NEAREST)
		sample |= gpu::SAMPLE_MIP_NEAREST;
	if (t->min_filter == GL_NEAREST_MIPMAP_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= gpu::SAMPLE_MIP_LINEAR;
	// GL_CLAMP and GL_CLAMP_TO_EDGE both hold the coordinate; what GL_CLAMP
	// does more is in hand_sampling()
	if (t->wrap_s != GL_REPEAT)
		sample |= gpu::SAMPLE_CLAMP_S;
	if (t->wrap_t != GL_REPEAT)
		sample |= gpu::SAMPLE_CLAMP_T;
	if (t->target == GL_TEXTURE_3D && t->wrap_r != GL_REPEAT)
		sample |= gpu::SAMPLE_CLAMP_R;
	max_level = (uint8)levels;
	// OpenGL 1.2's GL_TEXTURE_MIN_LOD and GL_TEXTURE_MAX_LOD (3.8.5): the
	// level of detail is kept between them, counted from the base level
	min_lod = base + (t->min_lod > 0 ? t->min_lod : 0);
	max_lod = t->max_lod < 1000 ? base + t->max_lod : 1000;
	// A 1D or 2D texture whose base level is not level 0 is not left to the
	// sampler, which would judge magnifying against level 0: see hand_sampling()
}

// A texture's border colour as one of its texels would be kept (see
// base_pixel in gl_texture.cpp): what its base format has of it
static void border_texel(const Texture *t, float *out)
{
	const float *b = t->border_color;
	float c[4] = {clamp01(b[0]), clamp01(b[1]), clamp01(b[2]), clamp01(b[3])};
	switch (t->base) {
	case GL_RGB: c[3] = 1; break;
	case GL_LUMINANCE: c[1] = c[2] = c[0]; c[3] = 1; break;
	case GL_LUMINANCE_ALPHA: c[1] = c[2] = c[0]; break;
	case GL_ALPHA: c[0] = c[1] = c[2] = 1; break;
	case GL_INTENSITY: c[1] = c[2] = c[3] = c[0]; break;
	}
	memcpy(out, c, sizeof(c));
}

// The size of a level of a 1D or 2D texture, inside its border
static inline int level_dim(int size, int level)
{
	return (size >> level) > 1 ? size >> level : 1;
}

// The image the engine samples a texture's border texels from: every
// level from the base level on as it was given, border included, side by
// side (gpu::HAND_TEXELS). False if it cannot be made.
static bool border_atlas(Texture *t, bool one_d)
{
	if (t->gpu_atlas && !t->atlas_stale)
		return true;
	const int base = t->base_level, bw = level_dim(t->w, base), bh = level_dim(t->h, base);
	int aw, ah;
	gpu::hand_atlas_size(bw, bh, one_d, aw, ah);
	std::vector<uint32> image((size_t)aw * ah, 0);
	for (int level = base; level < t->levels && level < MAX_LEVELS; level++) {
		const int lw = t->level_w[level], lh = one_d ? 1 : t->level_h[level];
		if (!(t->defined & (1u << level)) || !t->level_border[level] || t->bordered[level].size() != (size_t)lw * lh)
			continue;
		const int x0 = gpu::hand_atlas_x(bw, level - base);
		if (x0 + lw > aw || lh > ah)
			continue;
		for (int y = 0; y < lh; y++)
			memcpy(&image[(size_t)y * aw + x0], &t->bordered[level][(size_t)y * lw], (size_t)lw * 4);
	}
	if (t->gpu_atlas)
		gpu::TextureDelete(t->gpu_atlas);
	t->gpu_atlas = gpu::TextureNew(aw, ah, &image[0]);
	t->atlas_stale = false;
	return t->gpu_atlas != NULL;
}

// GL_CLAMP where a linear filter can reach past the texture's edge (OpenGL
// 1.2.1, 3.8.5): the texels beyond are the border's, its texels where the
// image was given with a border and its colour (GL_TEXTURE_BORDER_COLOR)
// otherwise, so that the edge fades to the border by a half. No GPU sampler
// does that, and the engine samples such a texture by hand ('hand': see
// gpu_draw.h). Under the nearest filters GL_CLAMP never reaches the border,
// and nothing is set here for it; nor for GL_REPEAT and GL_CLAMP_TO_EDGE.
//
// A base level other than level 0 (3.8.3) is sampled by hand too, whatever
// the filters and wrap modes: the level of detail, and with it the choice
// between the magnifying and the minifying filter (3.8.7), is counted from
// the base level, and the GPU texture of a 1D or 2D texture holds every
// level from 0, against which a sampler would count.
static void hand_sampling(const Texture *t, bool one_d, uint8 max_level, void *&gpu_texture, uint8 &hand, uint8 &hand_base,
	uint16 &w, uint16 &h, float *border)
{
	const int base = t->base_level;
	// The usual texture first: nothing of it is by hand
	if (base == 0 && t->wrap_s != GL_CLAMP && t->wrap_t != GL_CLAMP)
		return;
	const bool linear = t->mag_filter == GL_LINEAR || t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST
		|| t->min_filter == GL_LINEAR_MIPMAP_LINEAR;
	uint8 bits = 0;
	if (linear && t->wrap_s == GL_CLAMP)
		bits |= gpu::HAND_BORDER_S;
	if (linear && t->wrap_t == GL_CLAMP && !one_d)
		bits |= gpu::HAND_BORDER_T;
	if (!bits && base == 0)
		return;
	const bool borders = bits != 0;
	if (!borders)
		bits |= gpu::HAND_ON;
	if (one_d)
		bits |= gpu::HAND_1D;
	hand_base = (uint8)base;
	w = (uint16)level_dim(t->w, base);
	h = (uint16)level_dim(t->h, base);
	border_texel(t, border);
	// Border texels, where every level that can be drawn was given with them
	bool texels = borders;
	for (int level = base; level <= max_level && texels; level++)
		texels = t->level_border[level] != 0;
	if (texels && border_atlas(const_cast<Texture *>(t), one_d)) {
		bits |= gpu::HAND_TEXELS;
		gpu_texture = t->gpu_atlas;
	}
	hand = bits;
}

// The same for a 3D texture (3.8.5 with three coordinates): GL_CLAMP under
// a linear filter reaches the border on each axis that has it. Its GPU
// texture starts at the base level, so that needs nothing here.
static void hand_sampling_3d(const Texture *t, void *&gpu_texture, uint8 &hand, uint16 &w, uint16 &h, uint16 &d, float *border)
{
	const bool linear = t->mag_filter == GL_LINEAR || t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST
		|| t->min_filter == GL_LINEAR_MIPMAP_LINEAR;
	if (!linear)
		return;
	uint8 bits = 0;
	if (t->wrap_s == GL_CLAMP)
		bits |= gpu::HAND_BORDER_S;
	if (t->wrap_t == GL_CLAMP)
		bits |= gpu::HAND_BORDER_T;
	if (t->wrap_r == GL_CLAMP)
		bits |= gpu::HAND_BORDER_R;
	if (!bits)
		return;
	w = (uint16)t->w;
	h = (uint16)t->h;
	d = (uint16)t->d;
	border_texel(t, border);
	if (void *atlas = volume_atlas(*const_cast<Texture *>(t))) {
		bits |= gpu::HAND_TEXELS;
		gpu_texture = atlas;
	}
	hand = bits;
}

// The units the engine draws: the second only where its shaders sample it
int units_available()
{
	const int n = gpu::TextureUnits();
	return n < MAX_UNITS ? n : MAX_UNITS;
}

// Whether a combiner may name another unit's texture as a source
// (ARB_texture_env_crossbar): where there are combiners and two units
bool crossbar_available()
{
	return units_available() >= 2 && gpu::Combiners();
}

// The colour channels not written, as State::color_mask_off has them. Alpha
// is written only where the format has it.
static uint8 color_mask_off(const Context *c)
{
	const Attribs &a = c->a;
	if (a.draw_buffer == 0)
		return 0xf;				// glDrawBuffer(GL_NONE): no colour is written
	return (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8);
}

static void stencil_state(const Attribs &a, gpu::State &s)
{
	s.stencil_func = (uint8)compare_func(a.stencil_func);
	s.stencil_mask = (uint8)a.stencil_value_mask;
	s.stencil_ref = (uint8)a.stencil_ref;	// Not masked: REPLACE stores it whole, and the compare masks it
	s.stencil_write = (uint8)a.stencil_writemask;
	s.stencil_fail = (uint8)stencil_op(a.stencil_fail);
	s.stencil_zfail = (uint8)stencil_op(a.stencil_zfail);
	s.stencil_zpass = (uint8)stencil_op(a.stencil_zpass);
}

// The texture environments, as OpenGL 1.1's table 3.11 and
// ARB_texture_env_add have them for each base format. A texture is kept on
// the GPU with its base format applied: one for the colours it lacks (as
// GL_ALPHA's) or for its alpha (GL_RGB, GL_LUMINANCE), so GL_MODULATE is a
// product for all of them. The others need to know what the texture has.

// Unit 1 is applied to what unit 0 made (or to the colour, if unit 0
// draws nothing), in the shader: see rave.frag.hlsl
// Returns unit 1's texture, or NULL where the unit draws nothing.
// Whether unit 1 can draw at all: not where the engine has one unit
static bool unit1_there(Context *c)
{
	if (c->a.tu[1].texture_2d && units_available() < 2) {
		Missing("texture unit 1 (this build's Direct3D shaders have one sampler)");
		return false;
	}
	return true;
}

// Unit 1's texture t1, and what its environment does with what unit 0 left
static void unit1_state(Context *c, const Texture *t1, gpu::State &s)
{
	const TexUnit &unit = c->a.tu[1];
	s.texture1 = t1->gpu;
	s.volume1 = t1->target == GL_TEXTURE_3D;
	sampling(t1, s.sample1, s.filter1, s.max_level1, s.min_lod1, s.max_lod1);
	if (!s.volume1)
		hand_sampling(t1, !unit.texture_2d, s.max_level1, s.texture1, s.hand1, s.hand_base1, s.tex_w1, s.tex_h1, s.border_color1);
	else
		hand_sampling_3d(t1, s.texture1, s.hand1, s.tex_w1, s.tex_h1, s.tex_d1, s.border_color1);
	s.lod_bias1 = unit.lod_bias;
	const bool alpha_only = t1->base == GL_ALPHA, intensity = t1->base == GL_INTENSITY;
	switch (unit.env_mode) {
	case GL_REPLACE:
		s.env1 = alpha_only ? gpu::ENV1_REPLACE_ALPHA : has_alpha(t1->base) ? gpu::ENV1_REPLACE : gpu::ENV1_REPLACE_RGB;
		break;
	case GL_DECAL: s.env1 = gpu::ENV1_DECAL; break;
	case GL_ADD:
		s.env1 = alpha_only ? gpu::ENV1_MODULATE : intensity ? gpu::ENV1_ADD_ALL : gpu::ENV1_ADD;
		break;
	case GL_BLEND:
		s.env1 = alpha_only ? gpu::ENV1_MODULATE : intensity ? gpu::ENV1_BLEND_ALL : gpu::ENV1_BLEND;
		if (!alpha_only)
			memcpy(s.env_color1, unit.env_color, sizeof(s.env_color1));
		break;
	default:		// GL_MODULATE; GL_COMBINE_EXT is combiner_state()'s, and only without combiners comes to this
		s.env1 = gpu::ENV1_MODULATE;
		break;
	}
}

// Unit 0's texture t, and what its environment does with the vertex colour
static void unit0_state(const Attribs &a, const Texture *t, gpu::State &s, Env &env)
{
	s.texture = t->gpu;
	s.volume = t->target == GL_TEXTURE_3D;
	sampling(t, s.sample, s.filter, s.max_level, s.min_lod, s.max_lod);
	if (!s.volume)
		hand_sampling(t, !a.tu[0].texture_2d, s.max_level, s.texture, s.hand, s.hand_base, s.tex_w, s.tex_h, s.border_color);
	else
		hand_sampling_3d(t, s.texture, s.hand, s.tex_w, s.tex_h, s.tex_d, s.border_color);
	s.lod_bias = a.tu[0].lod_bias;

	env.textured = true;
	uint32 mode = a.tu[0].env_mode;
	// A texture of alpha alone has no colour to add or blend: the colour
	// stays and the alphas are multiplied, which is what GL_MODULATE does
	if (t->base == GL_ALPHA && (mode == GL_ADD || mode == GL_BLEND))
		mode = GL_MODULATE;
	const bool intensity = t->base == GL_INTENSITY;
	switch (mode) {
	case GL_REPLACE:
		s.tex_op = t->base == GL_ALPHA ? 1 : 0;
		env.kd_color = t->base == GL_ALPHA;
		env.alpha_one = has_alpha(t->base);
		break;
	case GL_DECAL:
		s.tex_op = gpu::TEXOP_DECAL;
		break;
	case GL_ADD:
		s.tex_op = gpu::TEXOP_MODULATE | gpu::TEXOP_HIGHLIGHT | (intensity ? gpu::TEXOP_ALPHA_ADD : 0);
		env.ks_color = true;
		break;
	case GL_BLEND:
		// The colour goes from the fragment's to the environment's by the
		// texture's; an intensity texture does the same with alpha
		s.tex_op = gpu::TEXOP_BLEND | (intensity ? gpu::TEXOP_ALPHA_BLEND : 0);
		memcpy(s.env_color, a.tu[0].env_color, sizeof(s.env_color));
		break;
	default:		// GL_MODULATE; GL_COMBINE_EXT is combiner_state()'s, and only without combiners comes to this
		s.tex_op = gpu::TEXOP_MODULATE;
		env.kd_color = true;
		break;
	}
	// Fog after texturing: the colour is scaled (bit 1) and highlighted (bit 2) by
	// what emit() gives, which holds the fog factor and the fog colour
	if (a.fog)
		s.tex_op |= 3;
}

// --- The texture environment as a combiner ---
//
// GL_COMBINE_EXT (EXT_texture_env_combine's addition to 3.8.9, with what
// ARB_texture_env_combine and the two texture_env_dot3 extensions add to
// it): the unit's colour and alpha are each a function of up to three
// arguments, each a source (the unit's texture, its environment colour,
// the fragment's colour, what the unit before left) seen through an
// operand, then scaled by 1, 2 or 4 and kept between 0 and 1. The engine
// draws that as gpu::Combine says.
//
// Every older environment is such a combiner too, for each base format
// (OpenGL 1.2.1's table 3.11 and ARB_texture_env_add; GL_BLEND needs the
// texture's colour as the third argument, which the ARB's extension
// allows). So where one unit is a combiner the other is drawn as one as
// well, and the engine has one way of drawing two units of combiners
// instead of every pairing of the two kinds.

static unsigned combine_source(uint32 source)
{
	switch (source) {
	case GL_CONSTANT_EXT: return gpu::CS_CONSTANT;
	case GL_PRIMARY_COLOR_EXT: return gpu::CS_PRIMARY;
	case GL_PREVIOUS_EXT: return gpu::CS_PREVIOUS;
	}
	return gpu::CS_TEXTURE;			// GL_TEXTURE, or a unit's by its number
}

// How many arguments a combiner's function takes
static int combine_arguments(uint32 f)
{
	return f == GL_REPLACE ? 1 : f == GL_INTERPOLATE_EXT ? 3 : 2;
}

// Whether the combiner of unit u takes the texture of the other unit, by
// its number (ARB_texture_env_crossbar). Only the arguments its functions
// take count, and alpha's function does not where GL_DOT3_RGBA puts the
// dot product in alpha: the text says "references" and no more.
static bool takes_other(const TexUnit &unit, int u)
{
	if (unit.env_mode != GL_COMBINE_EXT)
		return false;
	const uint32 other = GL_TEXTURE0_ARB + 1 - u;
	const bool rgba = unit.combine_rgb == GL_DOT3_RGBA_ARB || unit.combine_rgb == GL_DOT3_RGBA_EXT;
	const int n_rgb = combine_arguments(unit.combine_rgb), n_alpha = rgba ? 0 : combine_arguments(unit.combine_alpha);
	for (int i = 0; i < 3; i++)
		if ((i < n_rgb && unit.source_rgb[i] == other) || (i < n_alpha && unit.source_alpha[i] == other))
			return true;
	return false;
}

static unsigned combine_function(uint32 f)
{
	switch (f) {
	case GL_REPLACE: return gpu::CF_REPLACE;
	case GL_ADD: return gpu::CF_ADD;
	case GL_ADD_SIGNED_EXT: return gpu::CF_ADD_SIGNED;
	case GL_INTERPOLATE_EXT: return gpu::CF_INTERPOLATE;
	case GL_SUBTRACT_ARB: return gpu::CF_SUBTRACT;
	case GL_DOT3_RGB_ARB: case GL_DOT3_RGB_EXT: return gpu::CF_DOT3_RGB;
	case GL_DOT3_RGBA_ARB: case GL_DOT3_RGBA_EXT: return gpu::CF_DOT3_RGBA;
	}
	return gpu::CF_MODULATE;
}

// The combiner that the environment of unit u is, for its texture t.
// 'other' is the other unit's texture where that unit has one to take
// (see crossbar_units), else NULL. With 'pass' the unit only hands on what
// the unit before left: its texture is there for the other unit to take.
static gpu::Combine combiner_of(const TexUnit &unit, int u, const Texture *t, const Texture *other, bool pass)
{
	using namespace gpu;
	Combine cb;
	if (pass) {
		cb.rgb = combine_rgb(CF_REPLACE, combine_arg(CS_PREVIOUS, CO_COLOR));
		cb.alpha = combine_alpha(CF_REPLACE, combine_arg(CS_PREVIOUS, 0));
		return cb;
	}
	const bool colour = t->base != GL_ALPHA;
	if (unit.env_mode == GL_COMBINE_EXT) {
		unsigned rgb[3], alpha[3];
		uint32_t others = 0;
		uint16_t others_alpha = 0;
		for (int i = 0; i < 3; i++) {
			rgb[i] = combine_arg(combine_source(unit.source_rgb[i]), unit.operand_rgb[i] - GL_SRC_COLOR);
			alpha[i] = combine_arg(combine_source(unit.source_alpha[i]), unit.operand_alpha[i] == GL_ONE_MINUS_SRC_ALPHA ? 1 : 0);
			// The other unit's texture by its number. Where that unit has
			// none, the argument is one the functions do not take.
			if (other && unit.source_rgb[i] == (uint32)(GL_TEXTURE0_ARB + 1 - u))
				others |= COMBINE_OTHER_RGB << i;
			if (other && unit.source_alpha[i] == (uint32)(GL_TEXTURE0_ARB + 1 - u))
				others_alpha |= COMBINE_OTHER_ALPHA << i;
		}
		if (others && other->base == GL_ALPHA)
			others |= COMBINE_OTHER_NO_COLOR;
		// A texture's missing alpha is one in its texels as the engine has
		// them; a missing colour is one there too, and black as a source
		// (the extensions' table 3.23)
		cb.rgb = combine_rgb(combine_function(unit.combine_rgb), rgb[0], rgb[1], rgb[2]) | (colour ? 0 : COMBINE_NO_COLOR) | others;
		cb.alpha = combine_alpha(combine_function(unit.combine_alpha), alpha[0], alpha[1], alpha[2]) | others_alpha;
		// EXT_texture_env_dot3's two functions are not scaled, the ARB's are
		// (ARB_texture_env_dot3, issue 2)
		const bool unscaled = unit.combine_rgb == GL_DOT3_RGB_EXT || unit.combine_rgb == GL_DOT3_RGBA_EXT;
		cb.rgb_scale = unscaled ? 1 : (uint8_t)unit.rgb_scale;
		cb.alpha_scale = (uint8_t)unit.alpha_scale;
		return cb;
	}
	// The older environments. What a base format lacks, the unit before
	// gives: its colour for GL_ALPHA, its alpha for those without alpha.
	const unsigned tc = combine_arg(CS_TEXTURE, CO_COLOR), pc = combine_arg(CS_PREVIOUS, CO_COLOR), kc = combine_arg(CS_CONSTANT, CO_COLOR);
	const unsigned ta = combine_arg(CS_TEXTURE, 0), pa = combine_arg(CS_PREVIOUS, 0), ka = combine_arg(CS_CONSTANT, 0);
	const bool alpha = has_alpha(t->base), intensity = t->base == GL_INTENSITY;
	cb.rgb = combine_rgb(CF_REPLACE, pc);
	cb.alpha = combine_alpha(CF_REPLACE, pa);
	switch (unit.env_mode) {
	case GL_REPLACE:
		if (colour)
			cb.rgb = combine_rgb(CF_REPLACE, tc);
		if (alpha)
			cb.alpha = combine_alpha(CF_REPLACE, ta);
		break;
	case GL_DECAL:		// GL_RGB and GL_RGBA only (see unit_texture); GL_RGB's alpha is one
		cb.rgb = combine_rgb(CF_INTERPOLATE, tc, pc, combine_arg(CS_TEXTURE, CO_ALPHA));
		break;
	case GL_BLEND:
		if (colour)
			cb.rgb = combine_rgb(CF_INTERPOLATE, kc, pc, tc);
		if (intensity)
			cb.alpha = combine_alpha(CF_INTERPOLATE, ka, pa, ta);
		else if (alpha)
			cb.alpha = combine_alpha(CF_MODULATE, pa, ta);
		break;
	case GL_ADD:
		if (colour)
			cb.rgb = combine_rgb(CF_ADD, pc, tc);
		if (alpha)
			cb.alpha = combine_alpha(intensity ? CF_ADD : CF_MODULATE, pa, ta);
		break;
	default:			// GL_MODULATE
		if (colour)
			cb.rgb = combine_rgb(CF_MODULATE, pc, tc);
		if (alpha)
			cb.alpha = combine_alpha(CF_MODULATE, pa, ta);
		break;
	}
	return cb;
}

// Whether the units, with textures t0 and t1 (NULL for a unit that draws
// nothing), are drawn as combiners. Those that are GL_COMBINE_EXT are; and
// so are the older environments where the older way of drawing them puts
// the fog in too early: with a second unit, which would be applied to the
// fogged colour, and under GL_ADD, whose sum would not be clamped before
// the fog (OpenGL 1.2.1, 3.10: the fog works on the colour that texturing
// leaves). Everything else is drawn as before.
static bool combiners_wanted(const Attribs &a, const Texture *t0, const Texture *t1)
{
	if (!t0 && !t1)
		return false;
	if ((t0 && a.tu[0].env_mode == GL_COMBINE_EXT) || (t1 && a.tu[1].env_mode == GL_COMBINE_EXT))
		return true;
	return a.fog && (t1 || a.tu[0].env_mode == GL_ADD);
}

// Another unit's texture as a combiner's source (ARB_texture_env_crossbar),
// for the units' textures t0 and t1 as unit_texture() gave them. A unit
// whose combiner takes the texture of a unit that is off, or has no
// complete texture, blends nothing (the text's issue 3): its texture
// becomes NULL here. And a unit that draws nothing itself, but is on with
// a complete texture that the other takes, gets that texture back, with
// pass[u] set: it is sampled, and hands on what came before it.
static void crossbar_units(Context *c, const Texture *&t0, const Texture *&t1, bool *pass)
{
	const Attribs &a = c->a;
	bool takes[2] = {t0 && takes_other(a.tu[0], 0), t1 && takes_other(a.tu[1], 1)};
	if (!takes[0] && !takes[1])
		return;
	const Texture *valid[2] = {unit_valid_texture(c, 0), unit1_there(c) ? unit_valid_texture(c, 1) : NULL};
	if (takes[0] && !valid[1]) {
		t0 = NULL;
		takes[0] = false;
	}
	if (takes[1] && !valid[0]) {
		t1 = NULL;
		takes[1] = false;
	}
	if (takes[1] && !t0) {
		t0 = valid[0];
		pass[0] = true;
	}
	if (takes[0] && !t1) {
		t1 = valid[1];
		pass[1] = true;
	}
}

// The units as combiners, in place of what unit0_state() and unit1_state()
// made of their environments. The vertices bring the fragment's colour as
// it is, and the fog in kd and ks (see emit), which the engine applies
// once both units are done.
// pass[u]: unit u has its texture only for the other to take.
static void combiner_state(const Attribs &a, const Texture *t0, const Texture *t1, const bool *pass, gpu::State &s, Env &env)
{
	s.tex_op = gpu::TEXOP_COMBINE | (a.fog ? gpu::TEXOP_MODULATE | gpu::TEXOP_HIGHLIGHT : 0);
	if (t0) {
		s.combine = combiner_of(a.tu[0], 0, t0, t1, pass[0]);
		memcpy(s.env_color, a.tu[0].env_color, sizeof(s.env_color));
	}
	if (t1) {
		s.env1 = gpu::ENV1_COMBINE;
		s.combine1 = combiner_of(a.tu[1], 1, t1, t0, pass[1]);
		memcpy(s.env_color1, a.tu[1].env_color, sizeof(s.env_color1));
	}
	env.textured = true;
	env.kd_color = env.ks_color = env.alpha_one = false;
}

static uint8 blend_op(uint32 equation)
{
	switch (equation) {
	case GL_FUNC_SUBTRACT_EXT: return gpu::BO_SUBTRACT;
	case GL_FUNC_REVERSE_SUBTRACT_EXT: return gpu::BO_REVERSE_SUBTRACT;
	case GL_MIN_EXT: return gpu::BO_MIN;
	case GL_MAX_EXT: return gpu::BO_MAX;
	}
	return gpu::BO_ADD;
}

// OpenGL's logic ops (glLogicOp with GL_COLOR_LOGIC_OP on; OpenGL 1.2.1,
// 4.1.9): the fragment's colour and the frame's are put together bit by
// bit, as the numbers the frame keeps. Five of the sixteen come out of a
// blend exactly, whatever the colours, and are drawn so: GL_CLEAR, GL_COPY,
// GL_NOOP, GL_SET, and GL_INVERT, which is one less the frame's colour. The
// rest need the bits, and are the engine's logic op (gpu::State::logic_op),
// which costs it a copy of the part of the frame they are drawn on.
// logic_state() is called only with GL_COLOR_LOGIC_OP on: off, nothing of
// this is in a draw's way.
static void logic_state(uint32 op, gpu::State &s)
{
	using namespace gpu;
	s.src_mode = SRC_DRAWN;
	s.src_factor = BF_ONE;
	s.dst_factor = BF_ZERO;
	s.blend_op = BO_ADD;
	switch (op) {
	case GL_CLEAR: s.src_factor = BF_ZERO; break;
	case GL_COPY: break;
	case GL_NOOP: s.src_factor = BF_ZERO; s.dst_factor = BF_ONE; break;
	case GL_INVERT: s.src_mode = SRC_ONE; s.src_factor = BF_ONE_MINUS_DST_COLOR; break;
	case GL_SET: s.src_mode = SRC_ONE; break;
	default:
		if (op > GL_CLEAR && op < GL_SET)
			s.logic_op = (uint8)(LOGIC_CLEAR + (op - GL_CLEAR));
		break;
	}
}

// The state to draw with now. False if nothing would be drawn.
bool make_state(Context *c, gpu::State &s, Env &env)
{
	const Attribs &a = c->a;
	if (a.alpha_test && a.alpha_func == GL_NEVER)
		return false;
	s.z_func = a.depth_test && c->format.depth ? compare_func(a.depth_func) : 0;
	s.z_write = a.depth_mask;
	s.stencil_test = a.stencil_test && c->stencil_ok;
	if (s.stencil_test)
		stencil_state(a, s);
	s.src_factor = a.blend ? blend_factor(a.blend_src) : gpu::BF_ONE;
	s.dst_factor = a.blend ? blend_factor(a.blend_dst) : gpu::BF_ZERO;
	if (a.blend) {
		s.blend_op = blend_op(a.blend_equation);
		if ((a.blend_src | a.blend_dst) & 0x8000)		// A constant factor (see draw_triangles for two)
			blend_constant(a, !constant_color(a.blend_src) && !constant_color(a.blend_dst), s);
	}
	// A logic op takes the place of blending
	if (logic_on(a))
		logic_state(a.logic_op, s);
	s.color_mask_off = color_mask_off(c);
	if (a.alpha_test && a.alpha_func != GL_ALWAYS) {
		s.alpha_func = compare_func(a.alpha_func);
		s.alpha_ref = clamp01(a.alpha_ref);
	}
	set_scissor(c, s, true);

	env.textured = env.kd_color = env.ks_color = env.alpha_one = false;
	env.fog = a.fog;
	for (int i = 0; i < 3; i++)
		env.fog_rgb[i] = clamp01(a.fog_color[i]);

	const Texture *t1 = unit1_there(c) ? unit_texture(c, 1) : NULL, *t0 = unit_texture(c, 0);
	bool pass[2] = {false, false};
	if (a.tu[0].env_mode == GL_COMBINE_EXT || a.tu[1].env_mode == GL_COMBINE_EXT)
		crossbar_units(c, t0, t1, pass);
	if (t1)
		unit1_state(c, t1, s);
	if (t0)
		unit0_state(a, t0, s, env);
	if (pass[0] || pass[1] || combiners_wanted(a, t0, t1)) {
		if (gpu::Combiners())
			combiner_state(a, t0, t1, pass, s, env);
		else
			Missing("the texture environment's combiners (this build's Direct3D shaders are older)");
	}
	// What the vertices need beyond gpu::Vertex
	env.volume = s.volume || s.volume1;
	// The colour sum (OpenGL 1.2.1, 3.9; EXT_secondary_color): lighting's
	// highlights where they are kept apart, which need no GL_COLOR_SUM_EXT;
	// without lighting, the current secondary colour where that is enabled.
	// Lighting with a single colour has a secondary colour of 0.
	env.sum = sum_wanted(a);
	env.more = env.volume || env.sum;
	return true;
}


// --- Primitives ---

// Triangles drawn in the state make_state() gave. Two cases take two
// passes: the two logic ops above, and blend factors that need the blend
// colour as one's constant and its alpha as the other's. There the frame
// is first scaled by the destination factor, and the source, scaled by
// its factor, is then added to it (or taken from it, as the equation
// says): each triangle by itself, so that where two of one draw lie over
// each other the second blends with the first's result.
void draw_triangles(Context *c, const gpu::State &s, const gpu::Vertex *v, int n, const gpu::VertexMore *more)
{
	const Attribs &a = c->a;
	if (two_constants(a) && s.src_factor >= gpu::BF_CONSTANT && s.src_factor <= gpu::BF_ONE_MINUS_CONSTANT
			&& s.dst_factor >= gpu::BF_CONSTANT && s.dst_factor <= gpu::BF_ONE_MINUS_CONSTANT) {
		gpu::State first = s, second = s;
		first.src_factor = gpu::BF_ZERO;
		blend_constant(a, constant_alpha(a.blend_dst), first);
		first.blend_op = gpu::BO_ADD;
		first.z_write = false;
		first.stencil_fail = first.stencil_zfail = first.stencil_zpass = gpu::SO_KEEP;
		second.dst_factor = gpu::BF_ONE;
		blend_constant(a, constant_alpha(a.blend_src), second);
		for (int i = 0; i + 2 < n; i += 3) {
			gpu::Draw(c->draw, first, v + i, 3, more ? more + i : NULL);
			gpu::Draw(c->draw, second, v + i, 3, more ? more + i : NULL);
		}
		return;
	}
	gpu::Draw(c->draw, s, v, n, more);
}

// Vertices as glBegin's mode puts them together
static inline void draw_prims_now(Context *c, uint32 mode, const Vtx *v, int n, bool cont, const VtxBack *back)
{
	if (n <= 0 || c->list_mode == GL_COMPILE)
		return;
	if (c->rm.mode != GL_RENDER) {		// Selection or feedback: nothing is drawn
		feedback_prims(c, mode, v, n, cont, back);
		return;
	}
	if (!c->target)
		return;
	gpu::State s;
	Env env;
	if (!make_state(c, s, env))
		return;
	user_planes(c->a, c->stacks[1].back(), env);
	c->as.out.clear();
	c->as.more.clear();
	c->as.height = c->h;
	assemble(c->a, env, mode, v, n, c->as, cont, back);
	if (c->a.polygon_stipple && mode >= GL_TRIANGLES && c->a.polygon_mode[0] == GL_FILL && c->a.polygon_mode[1] == GL_FILL)
		stipple_polygons(c, s);
	// What is antialiased comes apart from the rest (see Assembly)
	if (!c->as.cov_out.empty()) {
		gpu::DrawCovered(c->draw, s, &c->as.cov_out[0], &c->as.cov[0], (int)c->as.cov_out.size());
		c->as.cov_out.clear();
		c->as.cov.clear();
	}
	if (c->as.out.empty())
		return;
	const gpu::VertexMore *more = env.more && c->as.more.size() == c->as.out.size() ? &c->as.more[0] : NULL;
	draw_triangles(c, s, &c->as.out[0], (int)c->as.out.size(), more);
}

// With no memory left for the triangles, these vertices are not drawn and
// the error is GL_OUT_OF_MEMORY (2.5), instead of the emulator's end
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n, bool cont, const VtxBack *back)
{
	try {
		draw_prims_now(c, mode, v, n, cont, back);
	} catch (const std::bad_alloc &) {
		c->as.out.clear();
		c->as.more.clear();
		c->as.cov_out.clear();
		c->as.cov.clear();
		set_error(c, GL_OUT_OF_MEMORY);
	}
}

// Clears part of the target, or some of its channels: a rectangle over the
// scissor box of s that writes what is to be cleared
static void clear_rect(Context *c, gpu::State &s, bool color, bool depth, bool stencil, const float *argb)
{
	const Attribs &a = c->a;
	s.z_func = depth ? 7 : 0;
	s.z_write = depth;
	s.src_factor = gpu::BF_ONE;
	s.dst_factor = gpu::BF_ZERO;
	s.color_mask_off = color ? color_mask_off(c) : 0xf;
	if (stencil) {
		// Always passes, and replaces the stencil value where the write mask allows
		s.stencil_test = true;
		s.stencil_func = 7;
		s.stencil_ref = (uint8)a.clear_stencil;
		s.stencil_write = (uint8)a.stencil_writemask;
		s.stencil_fail = s.stencil_zfail = s.stencil_zpass = gpu::SO_REPLACE;
	}
	const float z = (float)(a.clear_depth < 0 ? 0 : a.clear_depth > 1 ? 1 : a.clear_depth);
	gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	const float x0 = s.sx, y0 = s.sy, x1 = s.sx + s.sw, y1 = s.sy + s.sh;
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i]; q[i].y = ys[i]; q[i].z = z; q[i].inv_w = 1;
		q[i].r = argb[1]; q[i].g = argb[2]; q[i].b = argb[3]; q[i].a = argb[0];
		q[i].kr = q[i].kg = q[i].kb = 1;
	}
	const gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	gpu::Draw(c->draw, s, tri, 6);
}

static void clear(Context *c, uint32 mask)
{
	if (mask & GL_ACCUM_BUFFER_BIT)
		accum_clear(c);
	if (!c->target || c->list_mode == GL_COMPILE)
		return;
	const Attribs &a = c->a;
	const bool any_color = a.draw_buffer != 0
		&& (a.color_mask[0] || a.color_mask[1] || a.color_mask[2] || (a.color_mask[3] && c->format.alpha));
	const bool color = (mask & GL_COLOR_BUFFER_BIT) && any_color;
	const bool depth = (mask & GL_DEPTH_BUFFER_BIT) && c->format.depth && a.depth_mask;
	// The stencil clears to its clear value under the write mask
	const uint8 stencil_wmask = (uint8)a.stencil_writemask;
	const bool stencil = (mask & GL_STENCIL_BUFFER_BIT) && c->stencil_ok && stencil_wmask != 0;
	if (!color && !depth && !stencil)
		return;

	gpu::State s;
	set_scissor(c, s, false);
	const bool whole = s.sx <= 0 && s.sy <= 0 && s.sx + s.sw >= c->w && s.sy + s.sh >= c->h;
	const bool all_color = a.color_mask[0] && a.color_mask[1] && a.color_mask[2];
	const float argb[4] = {c->format.alpha ? clamp01(a.clear_color[3]) : 1, clamp01(a.clear_color[0]),
		clamp01(a.clear_color[1]), clamp01(a.clear_color[2])};
	if (whole && (!color || all_color) && (!depth || a.clear_depth >= 1) && (!stencil || stencil_wmask == 0xff))
		gpu::Clear(c->draw, color, depth, argb, stencil, (uint8)a.clear_stencil);
	else
		clear_rect(c, s, color, depth, stencil, argb);
}

static uint32 on_Clear(Context *c, int, const Arg *a)
{
	clear(c, a[0].u);
	return 0;
}

const CallEntry draw_calls[] = {
	{F_glClear, on_Clear},
	{-1, NULL}
};

}	// namespace gl
