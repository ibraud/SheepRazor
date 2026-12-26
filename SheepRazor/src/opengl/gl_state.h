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
#include "gl_imaging.h"
#include "gl_light.h"
#include "gl_math.h"

#include <string.h>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace gl {

const int MAX_TEXTURE_SIZE = 1024;
const int MAX_LEVELS = 11;					// Down from MAX_TEXTURE_SIZE
const int MAX_3D_TEXTURE_SIZE = 128;		// GL_MAX_3D_TEXTURE_SIZE: Apple's has no 3D textures to take it from
// Modelview, projection, texture: as Apple's OpenGL 1.2.4; and the colour matrix (gl_imaging.h)
const size_t STACK_DEPTH[4] = {25, 5, 5, gl_imaging::COLOR_STACK_DEPTH};
const int MAX_UNITS = 2;					// Texture units the state has
const int COLOR_STACK = 2 + MAX_UNITS;		// The colour matrix stack in Context::stacks, after the units' texture stacks
const size_t ATTRIB_DEPTH = 16;
const size_t NAME_DEPTH = 100;				// glPushName, as Apple's
const int MAX_EVAL_ORDER = 10;				// As Apple's
const int MAX_PIXEL_MAP = 256;
const int HINTS = 8;						// glHint's targets (see hint_index in gl_modes.cpp)
// What Apple's renderer gives as the greatest point size and line width
// (GL_POINT_SIZE_RANGE, GL_LINE_WIDTH_RANGE). It draws larger ones all the
// same, at their size; here they are drawn at these, as OpenGL 1.2.1 says
// (3.3, 3.4.2). The ranges start at 0 and the granularity is 0, as Apple's:
// an antialiased point or line is drawn at any size up to these.
const float MAX_POINT_SIZE = 50, MAX_LINE_WIDTH = 10;


// --- Objects ---

struct Texture {
	void *gpu = NULL;
	int w = 0, h = 0, levels = 0;		// Of the GPU texture: level 0 and how many
	uint32 defined = 0;					// The levels given, a bit each
	uint32 base = GL_RGBA;				// Base format of the internal format of level 0
	uint32 internal = GL_RGBA;			// As the guest gave it
	uint32 target = 0;					// GL_TEXTURE_1D, GL_TEXTURE_2D or GL_TEXTURE_3D once bound, 0 before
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
	float max_anisotropy = 1;			// Kept for glGetTexParameter

	// A 3D texture (gl_texture3d.cpp): the GPU texture's depth, each level's
	// (border included), and GL_TEXTURE_WRAP_R. Every level of one keeps its
	// whole image in 'bordered', with or without a border.
	int d = 0;
	uint16 level_d[MAX_LEVELS] = {};
	uint32 wrap_r = GL_REPEAT;
	bool stale = false;					// The GPU texture is not made from the levels as they are now
	int32 gpu_base = 0;					// The level that is the GPU texture's level 0
	// OpenGL 1.2's level parameters: the levels drawn, and the range the
	// level of detail is kept in
	int32 base_level = 0, max_level = 1000;
	float min_lod = -1000, max_lod = 1000;
	// ARB_texture_compression (gl_compressed.cpp): what a level was given
	// as, where that was a compressed image, and how many bytes it was
	uint32 level_compressed[MAX_LEVELS] = {};	// The compressed format, or 0
	uint32 level_csize[MAX_LEVELS] = {};
	std::vector<uint8> compressed[MAX_LEVELS];	// The image as given, for glGetCompressedTexImage
	// For drawing a texture whose levels have border texels with GL_CLAMP
	// under a linear filter: all the levels in one image, borders included
	// (gpu::HAND_TEXELS). Made when such a draw comes (see gl_draw.cpp), and
	// stale once a level changes.
	void *gpu_atlas = NULL;
	bool atlas_stale = true;
};

// What a proxy texture's level was last given as; zeros where it could not be
struct ProxyLevel {
	int32 w = 0, h = 0, border = 0;
	uint32 internal = 0;
	int32 d = 0;						// GL_PROXY_TEXTURE_3D's
	uint32 compressed = 0, csize = 0;	// As Texture's level_compressed and level_csize
};

// A vertex after transformation. Its colours are those of a front face;
// a back face has the same, except under two-sided lighting (two_sided()),
// where each vertex also has a VtxBack, in an array beside the vertices.
struct Vtx {
	float c[4];		// Clip coordinates
	float col[4];
	float stq[3];	// Texture coordinates s, t and q of unit 0, after its texture matrix
	float st1[3];	// The same for unit 1
	float ez;		// Eye coordinate z, for fog; linear in clip coordinates, so clipping keeps it
	float r;		// Unit 0's texture coordinate r, for a 3D texture and for glFeedbackBuffer
	bool edge;		// glEdgeFlag: the edge from this vertex to the next is a boundary
	float r1;		// Unit 1's r
	// The secondary colour, which the colour sum adds once the textures are
	// done. Set only where the sum is made (sum_wanted).
	float sec[3];
};

// A vertex's colour and secondary colour for a back face, under two-sided
// lighting
struct VtxBack {
	float col[4];
	float sec[3];
};

// A vertex in window coordinates (y up, as OpenGL's). The GPU takes q into
// its 1/w: see projective().
struct WinV {
	float x, y, z, inv_w, s, t, q;
	float rq;		// 1/q where projective() put q into 1/w, else 0
	float s1, t1, q1;	// Unit 1's, which projective() leaves alone
	float fog;		// The fog factor at this vertex, 1 where there is no fog
	float r, r1;	// The third texture coordinate of unit 0 (as s and t) and of unit 1 (as s1 and t1)
	const float *col;
	const float *sec;	// The secondary colour, three values
};

struct ArrayPtr {
	bool on = false;
	int size = 4;
	uint32 type = GL_FLOAT;
	int stride = 0;
	uint32 ptr = 0;
	ArrayPtr() {}
	ArrayPtr(int s, uint32 t) : size(s), type(t) {}
	uint32 step() const { return stride ? stride : size * type_size(type); }
	// A pointer call keeps the stride in use, which is what glGet gives in
	// Apple's OpenGL 1.2.4: 16 for four floats given with a stride of 0
	void set_stride(int given) { stride = given ? given : size * type_size(type); }
};

// glTexGen's state for one of s, t, r and q. The planes of s and t start as
// the identity's rows for that coordinate, those of r and q as zero.
struct TexGen {
	bool on = false;
	uint32 mode = GL_EYE_LINEAR;
	float object_plane[4] = {0, 0, 0, 0};
	float eye_plane[4] = {0, 0, 0, 0};
	explicit TexGen(int i)
	{
		if (i < 2)
			object_plane[i] = eye_plane[i] = 1;
	}
	TexGen() {}
};

// The state glPushAttrib saves, all of it whatever the mask says
// What a texture unit keeps: its enable, binding, environment and current
// coordinates
struct TexUnit {
	bool texture_2d = false, texture_1d = false, texture_3d = false;
	uint32 bound_2d = 0, bound_1d = 0, bound_3d = 0;
	uint32 env_mode = GL_MODULATE;
	float env_color[4] = {0, 0, 0, 0};
	float lod_bias = 0;					// GL_TEXTURE_LOD_BIAS_EXT
	// The combiner, which is the environment where env_mode is
	// GL_COMBINE_EXT (see combiner_state in gl_draw.cpp): the functions, and
	// the source and operand of each of the three arguments, for the colour
	// and for alpha, and the two scales
	uint32 combine_rgb = GL_MODULATE, combine_alpha = GL_MODULATE;
	uint32 source_rgb[3] = {GL_TEXTURE, GL_PREVIOUS_EXT, GL_CONSTANT_EXT};
	uint32 source_alpha[3] = {GL_TEXTURE, GL_PREVIOUS_EXT, GL_CONSTANT_EXT};
	uint32 operand_rgb[3] = {GL_SRC_COLOR, GL_SRC_COLOR, GL_SRC_ALPHA};
	uint32 operand_alpha[3] = {GL_SRC_ALPHA, GL_SRC_ALPHA, GL_SRC_ALPHA};
	float rgb_scale = 1, alpha_scale = 1;	// 1, 2 or 4
	float texcoord[4] = {0, 0, 0, 1};
	TexGen texgen[4] = {TexGen(0), TexGen(1), TexGen(2), TexGen(3)};	// s, t, r, q
};

// State that is kept for the guest to read back and for glPushAttrib,
// and that drawing does not use, or not yet
struct Kept {
	float index = 1, clear_index = 0, fog_index = 0, raster_index = 1;
	uint32 index_mask = 0xffffffff;
	uint8 edge_flag = 1;				// The byte glEdgeFlag was given
	float grid1[2] = {0, 1}, grid2[4] = {0, 1, 0, 1};	// glMapGrid
	int32 grid1_n = 1, grid2_n[2] = {1, 1};
	float color_indexes[2][3] = {{0, 1, 1}, {0, 1, 1}};	// glMaterial's GL_COLOR_INDEXES, front and back
	bool specular_vector = false;		// GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE
};

struct Attribs {
	Kept k;
	std::set<uint32> enabled;			// For glIsEnabled; the flags below are the ones we use
	bool depth_test = false, blend = false, alpha_test = false, cull = false;
	bool scissor_test = false, offset_fill = false, offset_line = false, offset_point = false;
	uint32 depth_func = GL_LESS;
	uint8 depth_mask = 1;				// The byte glDepthMask was given, as glGet gives it back
	uint32 blend_src = GL_ONE, blend_dst = GL_ZERO;
	uint32 alpha_func = GL_ALWAYS;
	float alpha_ref = 0;
	uint32 cull_mode = GL_BACK, front_face = GL_CCW;
	uint32 shade_model = GL_SMOOTH;
	uint32 polygon_mode[2] = {GL_FILL, GL_FILL};	// Front, back
	float offset_factor = 0, offset_units = 0;
	float line_width = 1, point_size = 1;
	uint8 color_mask[4] = {1, 1, 1, 1};	// The bytes glColorMask was given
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
	float secondary[3] = {0, 0, 0};			// glSecondaryColor3EXT: its alpha is always 0
	float normal[3] = {0, 0, 1};
	bool normalize = false;				// GL_NORMALIZE
	light::State lit;					// Lighting and colour material
	bool raster_valid = true;			// glRasterPos was inside the clip volume
	float raster_pos[3] = {0, 0, 0};	// Window coordinates, y up, as glRasterPos left them
	float raster_w = 1;					// The clip coordinate w, which is what glGet gives as the fourth
	float raster_color[4] = {1, 1, 1, 1};
	float raster_secondary[3] = {0, 0, 0};
	float raster_tex[4] = {0, 0, 0, 1};	// Unit 0's texture coordinates, generated and through the texture matrix
	float raster_tex1[4] = {0, 0, 0, 1};	// Unit 1's, the same
	float raster_distance = 0;			// From the eye: the eye coordinate z without its sign
	float zoom[2] = {1, 1};				// glPixelZoom
	gl_image::Transfer transfer;		// glPixelTransfer
	gl_imaging::Modes img;				// The imaging subset's enables and pixel modes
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
	uint32 blend_equation = GL_FUNC_ADD_EXT;	// glBlendEquationEXT
	float blend_color[4] = {0, 0, 0, 0};		// glBlendColor: what the constant blend factors stand for
	bool logic_op_on = false;			// GL_COLOR_LOGIC_OP
	uint32 logic_op = GL_COPY;
	bool rescale_normal = false;		// GL_RESCALE_NORMAL_EXT
	bool point_smooth = false, line_smooth = false;	// GL_POINT_SMOOTH, GL_LINE_SMOOTH
	bool polygon_smooth = false;		// GL_POLYGON_SMOOTH
	bool color_sum = false;				// GL_COLOR_SUM_EXT
	uint32 hint[HINTS] = {GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE,
		GL_DONT_CARE};

	Attribs()
	{
		enabled.insert(GL_DITHER);		// On at the start, and nothing here dithers
	}
};

// Whether the colour sum is made (OpenGL 1.2.1, 3.9; EXT_secondary_color):
// with lighting, where the highlights are kept apart; without it, where
// GL_COLOR_SUM_EXT is on. Only then is a vertex given its secondary colour
// (Vtx::sec), which costs time on every vertex.
inline bool sum_wanted(const Attribs &a)
{
	return a.lit.lighting ? a.lit.separate_specular : a.color_sum;
}

// Whether back faces have colours of their own: two-sided lighting. Only
// then is a vertex given a VtxBack. glBegin to glEnd cannot change it.
inline bool two_sided(const Attribs &a)
{
	return a.lit.lighting && a.lit.two_side;
}

struct ClientAttribs {
	ArrayPtr vertex, color, normal = ArrayPtr(3, GL_FLOAT);
	ArrayPtr index = ArrayPtr(1, GL_FLOAT), edge_flag = ArrayPtr(1, GL_UNSIGNED_BYTE);	// Kept; drawing does not read them
	ArrayPtr texcoord[MAX_UNITS];
	ArrayPtr secondary = ArrayPtr(3, GL_FLOAT);		// glSecondaryColorPointerEXT
	int client_unit = 0;				// glClientActiveTextureARB
	int32 unpack_alignment = 4, unpack_row_length = 0, unpack_skip_rows = 0, unpack_skip_pixels = 0;
	int32 pack_alignment = 4, pack_row_length = 0, pack_skip_rows = 0, pack_skip_pixels = 0;
	bool unpack_swap = false, pack_swap = false;
	bool unpack_lsb = false, pack_lsb = false;           // unpack_lsb: the bit order of glBitmap
	// 3D images: the rows between one image and the next (0: the height), and the images skipped
	int32 unpack_image_height = 0, unpack_skip_images = 0, pack_image_height = 0, pack_skip_images = 0;
};

// What glPushAttrib and glPushClientAttrib keep: the state as it was, the
// groups asked for, and what belongs to those groups outside Attribs
struct SavedAttribs {
	Attribs a;
	uint32 mask;
	int matrix_mode;
	uint32 list_base;
	int active_unit;
	// The parameters of the textures bound to each unit (GL_TEXTURE_BIT)
	struct TexParams {
		uint32 min_filter, mag_filter, wrap_s, wrap_t;
		float priority, border_color[4];
		uint32 wrap_r;
		int32 base_level, max_level;
		float min_lod, max_lod;
	} tex[MAX_UNITS][3];				// 1D, 2D, 3D
};
struct SavedClientAttribs {
	ClientAttribs ca;
	uint32 mask = 0;
	int lock_first = 0, lock_count = 0;	// glLockArraysEXT's range goes with the arrays
};

// glRenderMode's state: the selection and feedback buffers and the name stack
struct Modes {
	uint32 mode = GL_RENDER;
	uint32 select_addr = 0, feedback_addr = 0;
	int32 select_size = 0, feedback_size = 0;
	uint32 feedback_type = GL_3D;
	std::vector<uint32> names;
	// Selection: the record being gathered
	bool hit = false;
	float zmin = 1, zmax = 0;
	int32 hits = 0;
	uint32 used = 0;					// Values written to the buffer in this mode
	bool overflow = false;
	bool line_reset = true;				// Feedback: the next line starts a strip
};

// An evaluator map: glMap1 or glMap2's control points, k values each
struct EvalMap {
	int k = 0;
	int order[2] = {1, 1};				// u, v (v is 1 for glMap1)
	float u[2] = {0, 1}, v[2] = {0, 1};
	std::vector<float> points;			// order[0] * order[1] * k, u running slowest as glGetMap gives them
};

// How the texture environment colours a vertex
struct Env {
	bool textured;
	bool kd_color;			// Scale the texture by the vertex colour, or by one
	bool ks_color;			// Add the vertex colour
	bool alpha_one;			// The vertex's alpha is one
	bool fog;				// Fog is on: the colours are blended with fog_rgb by each vertex's fog factor
	float fog_rgb[3];
	// What goes into gpu::VertexMore, where any of it is needed (see emit)
	bool more = false;		// Any of it: Assembly::more gets one for each vertex of Assembly::out
	bool volume = false;	// A unit draws a 3D texture: the third texture coordinates
	bool sum = false;		// The colour sum: the secondary colour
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
	std::vector<gpu::VertexMore> more;	// With Env::more, as many as out
	// The secondary colour of every vertex of the primitive being put
	// together, where it has one for all (flat shading); else NULL
	const float *flat_sec = NULL;
	// The vertices assemble() was given, and their back colours: NULL where
	// they have none (two_sided())
	const Vtx *base = NULL;
	const VtxBack *back = NULL;
	std::vector<Vtx> back_in;			// A clipped back face's corners with the back colours
	std::vector<const Vtx *> back_ptr;
	// The triangles of antialiased points, lines and polygons, apart: each
	// vertex with what the GPU works its pixel's coverage out from
	std::vector<gpu::Vertex> cov_out;
	std::vector<gpu::Cover> cov;
	std::vector<Vtx> clip_a, clip_b;
	std::vector<WinV> win;
};

// What an application's contexts share: textures, and the names of
// textures and display lists
struct Shared {
	std::map<uint32, Texture> textures;	// Name 0 is the default texture
	Texture default_1d;					// GL_TEXTURE_1D's texture of name 0
	Texture default_3d;					// GL_TEXTURE_3D's
	uint32 next_texture = 1, next_list = 1;
	std::map<uint32, std::shared_ptr<DisplayList> > lists;	// Made by glNewList
	std::set<uint32> reserved_lists;						// Named by glGenLists, not yet made
	std::set<Context *> contexts;
};

struct Context {
	Shared *shared;
	Format format;
	void *target = NULL;				// The front and back buffers: one picture
	// The auxiliary buffers: NULL until first named (select_buffers)
	void *aux[AUX_BUFFERS] = {NULL, NULL, NULL, NULL};
	// What a.draw_buffer and a.read_buffer name: 'target' or one of 'aux'.
	// Everything that draws goes to 'draw' and every read of colours
	// comes from 'read'; both are NULL only where 'target' is.
	void *draw = NULL, *read = NULL;
	int w = 0, h = 0;
	bool sized = false;
	bool stencil_ok = false;			// The target has stencil bits (see ContextSetSize)
	uint32 error = GL_NO_ERROR;

	// Modelview, projection, then each unit's texture; back() is current.
	// matrix_mode 2 is the active unit's texture stack (stack_index()), and
	// 3 the colour matrix stack, the last one here.
	std::vector<Matrix> stacks[2 + MAX_UNITS + 1];
	int matrix_mode = 0;
	Matrix mvp;
	bool mvp_valid = false;
	uint32 mvp_serial = 1;				// Changes with mvp
	bool texture_identity[MAX_UNITS] = {true, true};
	bool color_identity = true;			// The colour matrix is the identity
	int active_unit = 0;				// glActiveTextureARB; not part of the attribute stacks

	Attribs a;
	ClientAttribs ca;
	std::vector<SavedAttribs> attrib_stack;
	std::vector<SavedClientAttribs> client_attrib_stack;


	Modes rm;							// glRenderMode: selection and feedback
	EvalMap map1[9], map2[9];			// GL_MAP1_COLOR_4 to GL_MAP1_VERTEX_4, and GL_MAP2's

	// glLockArraysEXT: positions transformed once
	int lock_first = 0, lock_count = 0;
	std::vector<Vtx> lock_cache;
	std::vector<uint32> lock_serial;	// mvp_serial of each entry, 0 for none

	bool in_begin = false;
	uint32 prim_mode = 0;
	std::vector<Vtx> prim;
	std::vector<VtxBack> prim_back;		// Their back colours, as many, where two_sided(); else none
	// Very many vertices in one glBegin are drawn in parts (prim_full() in
	// gl_vertex.cpp): prim is never made larger than it is, except for a
	// polygon, which cannot be parted
	bool prim_cont = false;				// A part of this glBegin's vertices is drawn already
	bool prim_lost = false;				// No memory for them: nothing more is drawn until glEnd
	Vtx prim_first;						// A line loop's first vertex, for its last line

	uint32 list_name = 0;				// The list being made, for GL_LIST_INDEX
	uint32 list_mode = 0;				// GL_COMPILE or GL_COMPILE_AND_EXECUTE while a list is made, else 0
	std::shared_ptr<DisplayList> compiling;
	uint32 list_base = 0;
	int list_depth = 0;					// Lists running inside each other

	// Scratch
	Assembly as;
	std::vector<Vtx> verts;
	std::vector<VtxBack> verts_back;
	std::vector<uint32> indices;
	std::vector<int> slots;
	std::vector<uint32> pixels;
	std::vector<float> colors, values;	// An image as floats

	ProxyLevel proxy[3][MAX_LEVELS];	// GL_PROXY_TEXTURE_1D's, _2D's and _3D's levels
	gl_image::Maps maps;				// glPixelMap; not part of the attribute stacks
	gl_imaging::Objects img;			// The colour tables, filters, histogram and minimum and maximum; nor are these
	std::vector<float> img_room;		// Scratch for convolution
	std::vector<int16> accum;			// The accumulation buffer: w * h * 4, top row first; empty until used
	void *stipple_texture = NULL;		// The stipple pattern as a texture, made when first drawn with
	uint32 stipple_sum = 0;				// and what pattern it holds
	void *picture_texture = NULL;		// Small pictures of glBitmap and glDrawPixels side by side (gl_raster.cpp)
	int picture_x = 0, picture_y = 0;	// where the next one goes in it,
	int picture_row = 0;				// and the height of the row it goes in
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
	return mode == 2 ? 2 + c->active_unit : mode == 3 ? COLOR_STACK : mode;
}

inline Matrix &current_matrix(Context *c)
{
	return c->stacks[stack_index(c, c->matrix_mode)].back();
}

inline void matrix_changed(Context *c)
{
	if (c->matrix_mode == 2)
		c->texture_identity[c->active_unit] = is_identity(c->stacks[stack_index(c, 2)].back());
	else if (c->matrix_mode == 3)
		c->color_identity = is_identity(c->stacks[COLOR_STACK].back());
	else {
		c->mvp_valid = false;
		c->mvp_serial++;
		if (c->mvp_serial == 0)
			c->mvp_serial = 1;
	}
}

// Whether a colour image meets any stage of the imaging subset on its way
// (gl_imaging.h): one is enabled, or the colour matrix or the scale and
// bias after it change a colour. Asked once an image, where the pixel
// path chooses how it goes.
inline bool imaging_on(const Context *c)
{
	return c->a.img.on != 0 || !c->color_identity || !c->a.img.post_matrix_plain();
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
