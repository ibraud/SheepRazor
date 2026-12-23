/*
 *  gl_state.h - What an OpenGL context keeps; for the files of this folder only
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_STATE_H
#define GL_STATE_H

#include "sysdeps.h"
#include "../gpu/gpu.h"		// The vertices and textures drawing ends in
#include "gl_context.h"
#include "gl_enums.h"
#include "gl_image.h"
#include "gl_light.h"
#include "gl_math.h"

#include <map>
#include <memory>
#include <set>
#include <vector>

namespace gl {

const int MAX_TEXTURE_SIZE = 1024;
const int MAX_LEVELS = 11;					// Down from MAX_TEXTURE_SIZE
const size_t STACK_DEPTH[3] = {32, 2, 2};	// Modelview, projection, texture
const int MAX_UNITS = 2;					// Texture units the state has
const size_t ATTRIB_DEPTH = 16;


// --- Objects ---

struct Texture {
	void *gpu = NULL;
	int w = 0, h = 0, levels = 0;		// Of the GPU texture: level 0 and how many
	uint32 defined = 0;					// The levels given, a bit each
	uint32 base = GL_RGBA;				// Base format of the internal format of level 0
	uint32 internal = GL_RGBA;			// As the guest gave it
	uint32 target = 0;					// GL_TEXTURE_1D or GL_TEXTURE_2D once bound, 0 before
	// What each level was given as, for glGetTexLevelParameter. A level with
	// a border keeps the whole image here, border included; the GPU has it
	// without (see tex_image).
	uint16 level_w[MAX_LEVELS] = {}, level_h[MAX_LEVELS] = {};	// Border included; 0 for a level not given
	uint32 level_internal[MAX_LEVELS] = {};
	uint8 level_border[MAX_LEVELS] = {};
	std::vector<uint32> bordered[MAX_LEVELS];
	float border_color[4] = {0, 0, 0, 0};
	uint32 min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
	uint32 wrap_s = GL_REPEAT, wrap_t = GL_REPEAT;
	float priority = 1;
};

// What a proxy texture's level was last given as; zeros where it could not be
struct ProxyLevel {
	int32 w = 0, h = 0, border = 0;
	uint32 internal = 0;
};

// A vertex after transformation
struct Vtx {
	float c[4];		// Clip coordinates
	float col[4];
	float bcol[4];	// The back colour, for two-sided lighting; else col
	float stq[3];	// Texture coordinates s, t and q of unit 0, after its texture matrix
	float st1[3];	// The same for unit 1
	float ez;		// Eye coordinate z, for fog; linear in clip coordinates, so clipping keeps it
};

// A vertex in window coordinates (y up, as OpenGL's). The GPU takes q into
// its 1/w: see projective().
struct WinV {
	float x, y, z, inv_w, s, t, q;
	float rq;		// 1/q where projective() put q into 1/w, else 0
	float s1, t1, q1;	// Unit 1's, which projective() leaves alone
	float fog;		// The fog factor at this vertex, 1 where there is no fog
	const float *col, *bcol;
};

struct ArrayPtr {
	bool on = false;
	int size = 4;
	uint32 type = GL_FLOAT;
	int stride = 0;
	uint32 ptr = 0;
	uint32 step() const { return stride ? stride : size * type_size(type); }
};

// glTexGen's state for one of s, t, r and q. The planes start as the
// identity's rows for that coordinate.
struct TexGen {
	bool on = false;
	uint32 mode = GL_EYE_LINEAR;
	float object_plane[4] = {0, 0, 0, 0};
	float eye_plane[4] = {0, 0, 0, 0};
	explicit TexGen(int i)
	{
		object_plane[i] = eye_plane[i] = 1;
	}
	TexGen() {}
};

// The state glPushAttrib saves, all of it whatever the mask says
// What a texture unit keeps: its enable, binding, environment and current
// coordinates
struct TexUnit {
	bool texture_2d = false;
	uint32 bound_2d = 0;
	bool texture_1d = false;			// GL_TEXTURE_1D: drawn where GL_TEXTURE_2D is off
	uint32 bound_1d = 0;
	uint32 env_mode = GL_MODULATE;
	float env_color[4] = {0, 0, 0, 0};
	float texcoord[4] = {0, 0, 0, 1};
	TexGen texgen[4] = {TexGen(0), TexGen(1), TexGen(2), TexGen(3)};	// s, t, r, q
};

struct Attribs {
	std::set<uint32> enabled;			// For glIsEnabled; the flags below are the ones we use
	bool depth_test = false, blend = false, alpha_test = false, cull = false;
	bool scissor_test = false, offset_fill = false, offset_line = false, offset_point = false;
	uint32 depth_func = GL_LESS;
	bool depth_mask = true;
	uint32 blend_src = GL_ONE, blend_dst = GL_ZERO;
	uint32 alpha_func = GL_ALWAYS;
	float alpha_ref = 0;
	uint32 cull_mode = GL_BACK, front_face = GL_CCW;
	uint32 shade_model = GL_SMOOTH;
	uint32 polygon_mode[2] = {GL_FILL, GL_FILL};	// Front, back
	float offset_factor = 0, offset_units = 0;
	float line_width = 1, point_size = 1;
	bool color_mask[4] = {true, true, true, true};
	float clear_color[4] = {0, 0, 0, 0};
	double clear_depth = 1;
	bool stencil_test = false;
	uint32 stencil_func = GL_ALWAYS;
	int32 stencil_ref = 0;				// Clamped to 0 to 255
	uint32 stencil_value_mask = 0xffffffff;
	uint32 stencil_fail = GL_KEEP, stencil_zfail = GL_KEEP, stencil_zpass = GL_KEEP;
	uint32 stencil_writemask = 0xffffffff;
	int32 clear_stencil = 0;
	uint32 draw_buffer = GL_BACK, read_buffer = GL_BACK;
	TexUnit tu[MAX_UNITS];
	int32 viewport[4] = {0, 0, 0, 0};
	double depth_near = 0, depth_far = 1;
	int32 scissor_box[4] = {0, 0, 0, 0};
	float color[4] = {1, 1, 1, 1};
	float normal[3] = {0, 0, 1};
	bool normalize = false;				// GL_NORMALIZE
	light::State lit;					// Lighting and colour material
	bool raster_valid = true;			// glRasterPos was inside the clip volume
	float raster_pos[3] = {0, 0, 0};	// Window coordinates, y up, as glRasterPos left them
	float raster_w = 1;					// 1 / the clip coordinate w, which is what glGet gives as the fourth
	float raster_color[4] = {1, 1, 1, 1};
	float raster_tex[4] = {0, 0, 0, 1};	// Unit 0's texture coordinates, divided by the clip coordinate w
	float raster_distance = 0;			// The eye coordinate z
	float zoom[2] = {1, 1};				// glPixelZoom
	gl_image::Transfer transfer;		// glPixelTransfer
	bool polygon_stipple = false;		// GL_POLYGON_STIPPLE
	uint8 stipple[128] = {};			// glPolygonStipple: 32 rows of 32 bits, the bottom row and the left bit first
	bool stipple_set = false;			// stipple is not the start-up pattern, which glGet gives as all ones
	bool line_stipple = false;			// GL_LINE_STIPPLE
	uint16 line_pattern = 0xffff;		// glLineStipple
	int32 line_repeat = 1;
	float clear_accum[4] = {0, 0, 0, 0};
	bool fog = false;
	uint32 fog_mode = GL_EXP;
	float fog_density = 1, fog_start = 0, fog_end = 1;
	float fog_color[4] = {0, 0, 0, 0};
	float clip_plane[6][4] = {};	// User clip planes in eye coordinates, as glClipPlane left them
	bool clip_on[6] = {};
};

struct ClientAttribs {
	ArrayPtr vertex, color, normal;
	ArrayPtr texcoord[MAX_UNITS];
	int client_unit = 0;				// glClientActiveTextureARB
	int32 unpack_alignment = 4, unpack_row_length = 0, unpack_skip_rows = 0, unpack_skip_pixels = 0;
	int32 pack_alignment = 4, pack_row_length = 0, pack_skip_rows = 0, pack_skip_pixels = 0;
	bool unpack_swap = false, pack_swap = false;
	bool unpack_lsb = false, pack_lsb = false;           // unpack_lsb: the bit order of glBitmap
	int32 pack_swap_given = 0, pack_lsb_given = 0;       // What glGet answers: the numbers as given
};

// How the texture environment colours a vertex
struct Env {
	bool textured;
	bool kd_color;			// Scale the texture by the vertex colour, or by one
	bool ks_color;			// Add the vertex colour
	bool alpha_one;			// The vertex's alpha is one
	bool fog;				// Fog is on: the colours are blended with fog_rgb by each vertex's fog factor
	float fog_rgb[3];
	// The enabled user clip planes, in clip coordinates (see user_planes)
	int nuser = 0;
	float user[6][4];
};

// A display list: its calls, the arguments of each, the client state that
// the array calls take, and the copies of the guest memory they read
struct Command {
	int f;
	uint32 first;		// Its arguments start here in DisplayList::args
	int snap;			// -1, or the index of its client state in DisplayList::snaps
};
struct DisplayList {
	std::vector<Command> cmds;
	std::vector<Arg> args;
	std::vector<ClientAttribs> snaps;
	std::vector<uint8> blob;
};

// Where primitives are put together (gl_primitive.h): the triangles that
// come out, and the working space of clipping
struct Assembly {
	int height = 0;						// Of the target: y is turned over into its pixels
	int stipple = 0;					// Pixels of stippled line so far (see draw_stippled)
	std::vector<gpu::Vertex> out;
	std::vector<Vtx> clip_a, clip_b;
	std::vector<WinV> win;
};

// What an application's contexts share: textures, and the names of
// textures and display lists
struct Shared {
	std::map<uint32, Texture> textures;	// Name 0 is the default texture
	Texture default_1d;					// GL_TEXTURE_1D's texture of name 0
	uint32 next_texture = 1, next_list = 1;
	std::map<uint32, std::shared_ptr<DisplayList> > lists;	// Made by glNewList
	std::set<uint32> reserved_lists;						// Named by glGenLists, not yet made
	std::set<Context *> contexts;
};

struct Context {
	Shared *shared;
	Format format;
	void *target = NULL;
	int w = 0, h = 0;
	bool sized = false;
	bool stencil_ok = false;			// The target has stencil bits (see ContextSetSize)
	uint32 error = GL_NO_ERROR;

	// Modelview, projection, then each unit's texture; back() is current.
	// matrix_mode 2 is the active unit's texture stack (stack_index()).
	std::vector<Matrix> stacks[2 + MAX_UNITS];
	int matrix_mode = 0;
	Matrix mvp;
	bool mvp_valid = false;
	uint32 mvp_serial = 1;				// Changes with mvp
	bool texture_identity[MAX_UNITS] = {true, true};
	int active_unit = 0;				// glActiveTextureARB; not part of the attribute stacks

	Attribs a;
	ClientAttribs ca;
	std::vector<Attribs> attrib_stack;
	std::vector<ClientAttribs> client_attrib_stack;

	// glLockArraysEXT: positions transformed once
	int lock_first = 0, lock_count = 0;
	std::vector<Vtx> lock_cache;
	std::vector<uint32> lock_serial;	// mvp_serial of each entry, 0 for none

	bool in_begin = false;
	uint32 prim_mode = 0;
	std::vector<Vtx> prim;

	uint32 list_mode = 0;				// GL_COMPILE or GL_COMPILE_AND_EXECUTE while a list is made, else 0
	std::shared_ptr<DisplayList> compiling;
	uint32 list_base = 0;
	int list_depth = 0;					// Lists running inside each other

	// Scratch
	Assembly as;
	std::vector<Vtx> verts;
	std::vector<uint32> indices;
	std::vector<int> slots;
	std::vector<uint32> pixels;
	std::vector<float> colors, values;	// An image as floats

	ProxyLevel proxy[2][MAX_LEVELS];	// GL_PROXY_TEXTURE_1D's and _2D's levels
	gl_image::Maps maps;				// glPixelMap; not part of the attribute stacks
	std::vector<int16> accum;			// The accumulation buffer: w * h * 4, top row first; empty until used
	void *stipple_texture = NULL;		// The stipple pattern as a texture, made when first drawn with
	uint32 stipple_sum = 0;				// and what pattern it holds
};


// --- The state every call works on ---

inline void set_error(Context *c, uint32 e)
{
	if (c->error == GL_NO_ERROR)
		c->error = e;
}

// The stack a matrix mode means now
inline int stack_index(const Context *c, int mode)
{
	return mode == 2 ? 2 + c->active_unit : mode;
}

inline Matrix &current_matrix(Context *c)
{
	return c->stacks[stack_index(c, c->matrix_mode)].back();
}

inline void matrix_changed(Context *c)
{
	if (c->matrix_mode == 2)
		c->texture_identity[c->active_unit] = is_identity(c->stacks[stack_index(c, 2)].back());
	else {
		c->mvp_valid = false;
		c->mvp_serial++;
		if (c->mvp_serial == 0)
			c->mvp_serial = 1;
	}
}

inline const Matrix &get_mvp(Context *c)
{
	if (!c->mvp_valid) {
		c->mvp = mul(c->stacks[1].back(), c->stacks[0].back());
		c->mvp_valid = true;
	}
	return c->mvp;
}

inline void mult_matrix(Context *c, const Matrix &m)
{
	Matrix &cur = current_matrix(c);
	cur = mul(cur, m);
	matrix_changed(c);
}

}

#endif
