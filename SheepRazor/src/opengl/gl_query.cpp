/*
 *  gl_query.cpp - glGet and the other queries of state
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "gl_tex12.h"
#include "gl_guest.h"
#include "gl_log.h"

#include <math.h>
#include <string.h>

namespace gl {

// --- Queries ---

// Whether a capability is on: GL_TEXTURE_2D is per unit
bool capability(const Context *c, uint32 cap)
{
	if (cap == GL_TEXTURE_2D)
		return c->a.tu[c->active_unit].texture_2d;
	if (cap == GL_TEXTURE_1D)
		return c->a.tu[c->active_unit].texture_1d;
	if (cap == GL_TEXTURE_3D)
		return c->a.tu[c->active_unit].texture_3d;
	if (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q)
		return c->a.tu[c->active_unit].texgen[cap - GL_TEXTURE_GEN_S].on;
	switch (cap) {
	case GL_VERTEX_ARRAY: return c->ca.vertex.on;
	case GL_NORMAL_ARRAY: return c->ca.normal.on;
	case GL_COLOR_ARRAY: return c->ca.color.on;
	case GL_INDEX_ARRAY: return c->ca.index.on;
	case GL_TEXTURE_COORD_ARRAY: return c->ca.texcoord[c->ca.client_unit].on;
	case GL_EDGE_FLAG_ARRAY: return c->ca.edge_flag.on;
	case GL_SECONDARY_COLOR_ARRAY_EXT: return c->ca.secondary.on;
	}
	return c->a.enabled.count(cap) != 0;
}

// --- glGet ---

// What a glGet name's values are, which says how each type of glGet gives
// them (6.1.2)
enum {
	Q_INT,		// Integers and enumerated values: as they are
	Q_FLOAT,	// glGetIntegerv rounds to the nearest integer
	Q_UNIT,		// Colours, normals and depths: glGetIntegerv scales 1 to the greatest integer and -1 to the least
	Q_BOOL
};

// A value as an integer: the nearest, or the nearest there is
static int32 round_to_int(double v)
{
	const double x = floor(v + 0.5);
	return x >= 2147483647.0 ? 0x7fffffff : x <= -2147483648.0 ? (int32)0x80000000 : (int32)x;
}

// glGetIntegerv's value for a colour, normal or depth c: ((2^32 - 1) c - 1) / 2,
// the INT row of table 4.7, which has 0 half way between -1 and 0: 0 here
static int32 unit_to_int(double v)
{
	return round_to_int((4294967295.0 * v - 1) * 0.5);
}

static int array_values(const ArrayPtr &p, int which, double *v)
{
	v[0] = which == 0 ? p.size : which == 1 ? p.type : p.stride;
	return 1;
}

// The capabilities glGet answers, which are not all that glIsEnabled does
static bool get_capability(uint32 pname)
{
	switch (pname) {
	case GL_POINT_SMOOTH: case GL_LINE_SMOOTH: case GL_LINE_STIPPLE: case GL_POLYGON_SMOOTH: case GL_POLYGON_STIPPLE:
	case GL_CULL_FACE: case GL_LIGHTING: case GL_COLOR_MATERIAL: case GL_FOG: case GL_DEPTH_TEST: case GL_STENCIL_TEST:
	case GL_NORMALIZE: case GL_ALPHA_TEST: case GL_DITHER: case GL_BLEND: case GL_INDEX_LOGIC_OP: case GL_COLOR_LOGIC_OP:
	case GL_SCISSOR_TEST: case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
	case GL_TEXTURE_1D: case GL_TEXTURE_2D: case GL_AUTO_NORMAL: case GL_RESCALE_NORMAL_EXT:
	case GL_TEXTURE_3D: case GL_COLOR_SUM_EXT: case GL_SECONDARY_COLOR_ARRAY_EXT:
		return true;
	}
	if (gl_imaging::capability_bit(pname))		// The imaging subset's stages
		return true;
	return (pname >= GL_MAP1_COLOR_4 && pname <= GL_MAP1_VERTEX_4) || (pname >= GL_MAP2_COLOR_4 && pname <= GL_MAP2_VERTEX_4);
}

// Values of a glGet query and what they are. Returns how many, or 0 for a
// name Apple's OpenGL does not answer either.
static int get_values(Context *c, uint32 pname, double *v, int &kind)
{
	const Attribs &a = c->a;
	const Kept &k = a.k;
	const ClientAttribs &ca = c->ca;
	const Format &f = c->format;
	const TexUnit &tu = a.tu[c->active_unit];
	kind = Q_INT;
#define ONE(x) do { v[0] = (double)(x); return 1; } while (0)
#define FOUR(p) do { for (int i = 0; i < 4; i++) v[i] = (p)[i]; return 4; } while (0)
	if (get_capability(pname)) {
		kind = Q_BOOL;
		ONE(capability(c, pname));
	}
	if (pname >= GL_PIXEL_MAP_I_TO_I_SIZE && pname <= GL_PIXEL_MAP_A_TO_A_SIZE)
		ONE(c->maps.map[pname - GL_PIXEL_MAP_I_TO_I_SIZE].size);
	switch (pname) {
	// The limits: Apple's
	case GL_MAX_TEXTURE_SIZE: ONE(MAX_TEXTURE_SIZE);
	case GL_MAX_LIGHTS: ONE(light::LIGHTS);
	case GL_MAX_CLIP_PLANES: ONE(6);
	case GL_MAX_EVAL_ORDER: ONE(MAX_EVAL_ORDER);
	case GL_MAX_LIST_NESTING: ONE(64);
	case GL_MAX_PIXEL_MAP_TABLE: ONE(MAX_PIXEL_MAP);
	case GL_MAX_ATTRIB_STACK_DEPTH: case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: ONE(ATTRIB_DEPTH);
	case GL_MAX_MODELVIEW_STACK_DEPTH: ONE(STACK_DEPTH[0]);
	case GL_MAX_PROJECTION_STACK_DEPTH: ONE(STACK_DEPTH[1]);
	case GL_MAX_TEXTURE_STACK_DEPTH: ONE(STACK_DEPTH[2]);
	case GL_MAX_NAME_STACK_DEPTH: ONE(NAME_DEPTH);
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: ONE(units_available());
	case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: kind = Q_FLOAT; ONE(16);
	case GL_SUBPIXEL_BITS: ONE(3);
	// How many vertices and indices glDrawRangeElements is best given at
	// most (2.8): advice, and any number is drawn. OpenGL 1.2's, and ours.
	case GL_MAX_ELEMENTS_VERTICES: case GL_MAX_ELEMENTS_INDICES: ONE(65536);
	case GL_POINT_SIZE_RANGE: kind = Q_FLOAT; v[0] = 0; v[1] = MAX_POINT_SIZE; return 2;
	case GL_LINE_WIDTH_RANGE: kind = Q_FLOAT; v[0] = 0; v[1] = MAX_LINE_WIDTH; return 2;
	// OpenGL 1.2's names for what is drawn without antialiasing (3.3, 3.4):
	// a whole number of pixels, 1 at least (whole_pixels() in gl_primitive.cpp)
	case GL_ALIASED_POINT_SIZE_RANGE: kind = Q_FLOAT; v[0] = 1; v[1] = MAX_POINT_SIZE; return 2;
	case GL_ALIASED_LINE_WIDTH_RANGE: kind = Q_FLOAT; v[0] = 1; v[1] = MAX_LINE_WIDTH; return 2;
	case GL_POINT_SIZE_GRANULARITY: case GL_LINE_WIDTH_GRANULARITY: kind = Q_FLOAT; ONE(0);
	// The drawable's buffers
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: ONE(f.color == 16 ? 5 : 8);
	case GL_ALPHA_BITS: ONE(f.alpha);
	case GL_DEPTH_BITS: ONE(f.depth ? DEPTH_BITS_SAID : 0);		// As Apple's says: see gl_context.h
	case GL_STENCIL_BITS: ONE(c->stencil_ok ? f.stencil : 0);
	case GL_INDEX_BITS: ONE(0);
	case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS: ONE(f.accum);
	case GL_AUX_BUFFERS: ONE(AUX_BUFFERS);
	case GL_DOUBLEBUFFER: kind = Q_BOOL; ONE(f.double_buffer);
	case GL_STEREO: case GL_INDEX_MODE: kind = Q_BOOL; ONE(0);
	case GL_RGBA_MODE: kind = Q_BOOL; ONE(1);
	case GL_DRAW_BUFFER: ONE(a.draw_buffer);
	case GL_READ_BUFFER: ONE(a.read_buffer);
	// Stencil: the masks are signed, as Apple's are
	case GL_STENCIL_CLEAR_VALUE: ONE(a.clear_stencil);
	case GL_STENCIL_FUNC: ONE(a.stencil_func);
	case GL_STENCIL_VALUE_MASK: ONE((int32)a.stencil_value_mask);
	case GL_STENCIL_REF: ONE(a.stencil_ref);
	case GL_STENCIL_FAIL: ONE(a.stencil_fail);
	case GL_STENCIL_PASS_DEPTH_FAIL: ONE(a.stencil_zfail);
	case GL_STENCIL_PASS_DEPTH_PASS: ONE(a.stencil_zpass);
	case GL_STENCIL_WRITEMASK: ONE((int32)a.stencil_writemask);
	// Matrices, the viewport and the depth range
	case GL_VIEWPORT: FOUR(a.viewport);
	case GL_SCISSOR_BOX: FOUR(a.scissor_box);
	case GL_DEPTH_RANGE: kind = Q_UNIT; v[0] = a.depth_near; v[1] = a.depth_far; return 2;
	case GL_MATRIX_MODE: ONE(c->matrix_mode == 3 ? (uint32)gl_imaging::MATRIX_MODE_COLOR : GL_MODELVIEW + c->matrix_mode);
	// The imaging subset's state that glGet answers (6.1.6, table 6.21 on)
	case gl_imaging::COLOR_MATRIX: case gl_imaging::TRANSPOSE_COLOR_MATRIX: {
		const Matrix &m = c->stacks[COLOR_STACK].back();
		kind = Q_FLOAT;
		for (int i = 0; i < 16; i++)
			v[i] = pname == gl_imaging::COLOR_MATRIX ? m.m[i] : m.m[(i % 4) * 4 + i / 4];
		return 16;
	}
	case gl_imaging::COLOR_MATRIX_STACK_DEPTH: ONE(c->stacks[COLOR_STACK].size());
	case gl_imaging::MAX_COLOR_MATRIX_STACK_DEPTH: ONE(gl_imaging::COLOR_STACK_DEPTH);
	case gl_imaging::POST_CONVOLUTION_RED_SCALE: case gl_imaging::POST_CONVOLUTION_GREEN_SCALE:
	case gl_imaging::POST_CONVOLUTION_BLUE_SCALE: case gl_imaging::POST_CONVOLUTION_ALPHA_SCALE:
		kind = Q_FLOAT; ONE(a.img.post_convolution_scale[pname - gl_imaging::POST_CONVOLUTION_RED_SCALE]);
	case gl_imaging::POST_CONVOLUTION_RED_BIAS: case gl_imaging::POST_CONVOLUTION_GREEN_BIAS:
	case gl_imaging::POST_CONVOLUTION_BLUE_BIAS: case gl_imaging::POST_CONVOLUTION_ALPHA_BIAS:
		kind = Q_FLOAT; ONE(a.img.post_convolution_bias[pname - gl_imaging::POST_CONVOLUTION_RED_BIAS]);
	case gl_imaging::POST_COLOR_MATRIX_RED_SCALE: case gl_imaging::POST_COLOR_MATRIX_GREEN_SCALE:
	case gl_imaging::POST_COLOR_MATRIX_BLUE_SCALE: case gl_imaging::POST_COLOR_MATRIX_ALPHA_SCALE:
		kind = Q_FLOAT; ONE(a.img.post_matrix_scale[pname - gl_imaging::POST_COLOR_MATRIX_RED_SCALE]);
	case gl_imaging::POST_COLOR_MATRIX_RED_BIAS: case gl_imaging::POST_COLOR_MATRIX_GREEN_BIAS:
	case gl_imaging::POST_COLOR_MATRIX_BLUE_BIAS: case gl_imaging::POST_COLOR_MATRIX_ALPHA_BIAS:
		kind = Q_FLOAT; ONE(a.img.post_matrix_bias[pname - gl_imaging::POST_COLOR_MATRIX_RED_BIAS]);
	case GL_MODELVIEW_MATRIX: case GL_PROJECTION_MATRIX: case GL_TEXTURE_MATRIX: {
		const Matrix &m = c->stacks[stack_index(c, pname - GL_MODELVIEW_MATRIX)].back();
		kind = Q_FLOAT;
		for (int i = 0; i < 16; i++)
			v[i] = m.m[i];
		return 16;
	}
	case GL_TRANSPOSE_MODELVIEW_MATRIX_ARB: case GL_TRANSPOSE_PROJECTION_MATRIX_ARB: case GL_TRANSPOSE_TEXTURE_MATRIX_ARB: {
		const Matrix &m = c->stacks[stack_index(c, pname - GL_TRANSPOSE_MODELVIEW_MATRIX_ARB)].back();
		kind = Q_FLOAT;
		for (int i = 0; i < 16; i++)
			v[i] = m.m[(i & 3) * 4 + (i >> 2)];
		return 16;
	}
	case GL_MODELVIEW_STACK_DEPTH: case GL_PROJECTION_STACK_DEPTH: case GL_TEXTURE_STACK_DEPTH:
		ONE(c->stacks[stack_index(c, pname - GL_MODELVIEW_STACK_DEPTH)].size());
	case GL_ATTRIB_STACK_DEPTH: ONE(c->attrib_stack.size());
	case GL_CLIENT_ATTRIB_STACK_DEPTH: ONE(c->client_attrib_stack.size());
	case GL_NAME_STACK_DEPTH: ONE(c->rm.names.size());
	// Current values
	case GL_CURRENT_COLOR: kind = Q_UNIT; FOUR(a.color);
	case GL_CURRENT_INDEX: kind = Q_FLOAT; ONE(k.index);
	case GL_CURRENT_NORMAL: kind = Q_UNIT; for (int i = 0; i < 3; i++) v[i] = a.normal[i]; return 3;
	case GL_CURRENT_TEXTURE_COORDS: kind = Q_FLOAT; FOUR(tu.texcoord);
	case GL_CURRENT_RASTER_COLOR: kind = Q_UNIT; FOUR(a.raster_color);
	case GL_CURRENT_RASTER_INDEX: kind = Q_FLOAT; ONE(k.raster_index);
	case GL_CURRENT_RASTER_TEXTURE_COORDS: kind = Q_FLOAT; FOUR(a.raster_tex);
	case GL_CURRENT_RASTER_POSITION:
		kind = Q_FLOAT;
		for (int i = 0; i < 3; i++)
			v[i] = a.raster_pos[i];
		v[3] = a.raster_w;
		return 4;
	case GL_CURRENT_RASTER_POSITION_VALID: kind = Q_BOOL; ONE(a.raster_valid);
	case GL_CURRENT_RASTER_DISTANCE: kind = Q_FLOAT; ONE(a.raster_distance);
	case GL_EDGE_FLAG: ONE(k.edge_flag);
	// Points, lines and polygons
	case GL_POINT_SIZE: kind = Q_FLOAT; ONE(a.point_size);
	case GL_LINE_WIDTH: kind = Q_FLOAT; ONE(a.line_width);
	case GL_LINE_STIPPLE_PATTERN: ONE(a.line_pattern);
	case GL_LINE_STIPPLE_REPEAT: ONE(a.line_repeat);
	case GL_POLYGON_MODE: v[0] = a.polygon_mode[0]; v[1] = a.polygon_mode[1]; return 2;
	case GL_CULL_FACE_MODE: ONE(a.cull_mode);
	case GL_FRONT_FACE: ONE(a.front_face);
	case GL_POLYGON_OFFSET_FACTOR: kind = Q_FLOAT; ONE(a.offset_factor);
	case GL_POLYGON_OFFSET_UNITS: kind = Q_FLOAT; ONE(a.offset_units);
	// Display lists
	case GL_LIST_MODE: ONE(c->list_mode);
	case GL_LIST_BASE: ONE(c->list_base);
	case GL_LIST_INDEX: ONE(c->list_mode ? c->list_name : 0);
	// Lighting
	case GL_LIGHT_MODEL_LOCAL_VIEWER: kind = Q_BOOL; ONE(a.lit.local_viewer);
	case GL_LIGHT_MODEL_TWO_SIDE: kind = Q_BOOL; ONE(a.lit.two_side);
	case GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE: kind = Q_BOOL; ONE(k.specular_vector);
	case GL_LIGHT_MODEL_AMBIENT: kind = Q_UNIT; FOUR(a.lit.ambient);
	case GL_SHADE_MODEL: ONE(a.shade_model);
	case GL_COLOR_MATERIAL_FACE: ONE(a.lit.cm_front ? a.lit.cm_back ? GL_FRONT_AND_BACK : GL_FRONT : GL_BACK);
	case GL_COLOR_MATERIAL_PARAMETER:
		ONE(a.lit.cm_props == light::CM_EMISSION ? GL_EMISSION : a.lit.cm_props == light::CM_AMBIENT ? GL_AMBIENT
			: a.lit.cm_props == light::CM_DIFFUSE ? GL_DIFFUSE : a.lit.cm_props == light::CM_SPECULAR ? GL_SPECULAR
			: GL_AMBIENT_AND_DIFFUSE);
	// Fog
	case GL_FOG_INDEX: kind = Q_FLOAT; ONE(k.fog_index);
	case GL_FOG_DENSITY: kind = Q_FLOAT; ONE(a.fog_density);
	case GL_FOG_START: kind = Q_FLOAT; ONE(a.fog_start);
	case GL_FOG_END: kind = Q_FLOAT; ONE(a.fog_end);
	case GL_FOG_MODE: ONE(a.fog_mode);
	case GL_FOG_COLOR: kind = Q_UNIT; FOUR(a.fog_color);
	// How fragments are tested and written
	case GL_DEPTH_WRITEMASK: kind = Q_BOOL; ONE(a.depth_mask);
	case GL_DEPTH_CLEAR_VALUE: kind = Q_UNIT; ONE(a.clear_depth);
	case GL_DEPTH_FUNC: ONE(a.depth_func);
	case GL_ALPHA_TEST_FUNC: ONE(a.alpha_func);
	case GL_ALPHA_TEST_REF: kind = Q_UNIT; ONE(a.alpha_ref);
	case GL_BLEND_SRC: ONE(a.blend_src);
	case GL_BLEND_DST: ONE(a.blend_dst);
	case GL_BLEND_COLOR_EXT: kind = Q_UNIT; FOUR(a.blend_color);
	case GL_BLEND_EQUATION_EXT: ONE(a.blend_equation);
	case GL_LOGIC_OP_MODE: ONE(a.logic_op);
	case GL_COLOR_CLEAR_VALUE: kind = Q_UNIT; FOUR(a.clear_color);
	case GL_COLOR_WRITEMASK: kind = Q_BOOL; FOUR(a.color_mask);
	case GL_INDEX_CLEAR_VALUE: kind = Q_FLOAT; ONE(k.clear_index);
	case GL_INDEX_WRITEMASK: ONE((int32)k.index_mask);
	case GL_ACCUM_CLEAR_VALUE: kind = Q_UNIT; FOUR(a.clear_accum);
	// Hints
	case GL_PERSPECTIVE_CORRECTION_HINT: case GL_POINT_SMOOTH_HINT: case GL_LINE_SMOOTH_HINT:
	case GL_POLYGON_SMOOTH_HINT: case GL_FOG_HINT:
		ONE(a.hint[pname - GL_PERSPECTIVE_CORRECTION_HINT]);
	case GL_TRANSFORM_HINT_APPLE: ONE(a.hint[5]);
	case GL_CLIP_VOLUME_CLIPPING_HINT_EXT: ONE(a.hint[6]);
	case GL_TEXTURE_COMPRESSION_HINT_ARB: ONE(a.hint[7]);
	// Textures
	case GL_ACTIVE_TEXTURE_ARB: ONE(GL_TEXTURE0_ARB + c->active_unit);
	case GL_CLIENT_ACTIVE_TEXTURE_ARB: ONE(GL_TEXTURE0_ARB + ca.client_unit);
	case GL_TEXTURE_BINDING_1D: ONE(tu.bound_1d);
	case GL_TEXTURE_BINDING_2D: ONE(tu.bound_2d);
	// Pixels
	case GL_UNPACK_SWAP_BYTES: kind = Q_BOOL; ONE(ca.unpack_swap);
	case GL_UNPACK_LSB_FIRST: kind = Q_BOOL; ONE(ca.unpack_lsb);
	case GL_UNPACK_ALIGNMENT: ONE(ca.unpack_alignment);
	case GL_UNPACK_ROW_LENGTH: ONE(ca.unpack_row_length);
	case GL_UNPACK_SKIP_ROWS: ONE(ca.unpack_skip_rows);
	case GL_UNPACK_SKIP_PIXELS: ONE(ca.unpack_skip_pixels);
	case GL_PACK_SWAP_BYTES: kind = Q_BOOL; ONE(ca.pack_swap);
	case GL_PACK_LSB_FIRST: kind = Q_BOOL; ONE(ca.pack_lsb);
	case GL_PACK_ALIGNMENT: ONE(ca.pack_alignment);
	case GL_PACK_ROW_LENGTH: ONE(ca.pack_row_length);
	case GL_PACK_SKIP_ROWS: ONE(ca.pack_skip_rows);
	case GL_PACK_SKIP_PIXELS: ONE(ca.pack_skip_pixels);
	case GL_MAP_COLOR: kind = Q_BOOL; ONE(a.transfer.map_color);
	case GL_MAP_STENCIL: kind = Q_BOOL; ONE(a.transfer.map_stencil);
	case GL_INDEX_SHIFT: ONE(a.transfer.index_shift);
	case GL_INDEX_OFFSET: ONE(a.transfer.index_offset);
	case GL_RED_SCALE: case GL_GREEN_SCALE: case GL_BLUE_SCALE: case GL_ALPHA_SCALE:
		kind = Q_FLOAT; ONE(a.transfer.scale[transfer_channel(pname)]);
	case GL_RED_BIAS: case GL_GREEN_BIAS: case GL_BLUE_BIAS: case GL_ALPHA_BIAS:
		kind = Q_FLOAT; ONE(a.transfer.bias[transfer_channel(pname)]);
	case GL_DEPTH_SCALE: kind = Q_FLOAT; ONE(a.transfer.depth_scale);
	case GL_DEPTH_BIAS: kind = Q_FLOAT; ONE(a.transfer.depth_bias);
	case GL_ZOOM_X: kind = Q_FLOAT; ONE(a.zoom[0]);
	case GL_ZOOM_Y: kind = Q_FLOAT; ONE(a.zoom[1]);
	// Evaluators
	case GL_MAP1_GRID_DOMAIN: kind = Q_FLOAT; v[0] = k.grid1[0]; v[1] = k.grid1[1]; return 2;
	case GL_MAP1_GRID_SEGMENTS: ONE(k.grid1_n);
	case GL_MAP2_GRID_DOMAIN: kind = Q_FLOAT; FOUR(k.grid2);
	case GL_MAP2_GRID_SEGMENTS: v[0] = k.grid2_n[0]; v[1] = k.grid2_n[1]; return 2;
	// Selection and feedback
	case GL_RENDER_MODE: ONE(c->rm.mode);
	case GL_FEEDBACK_BUFFER_SIZE: ONE(c->rm.feedback_size);
	case GL_FEEDBACK_BUFFER_TYPE: ONE(c->rm.feedback_type);
	case GL_SELECTION_BUFFER_SIZE: ONE(c->rm.select_size);
	// Arrays
	case GL_VERTEX_ARRAY_SIZE: case GL_VERTEX_ARRAY_TYPE: case GL_VERTEX_ARRAY_STRIDE:
		return array_values(ca.vertex, pname - GL_VERTEX_ARRAY_SIZE, v);
	case GL_NORMAL_ARRAY_TYPE: case GL_NORMAL_ARRAY_STRIDE:
		return array_values(ca.normal, pname - GL_NORMAL_ARRAY_TYPE + 1, v);
	case GL_COLOR_ARRAY_SIZE: case GL_COLOR_ARRAY_TYPE: case GL_COLOR_ARRAY_STRIDE:
		return array_values(ca.color, pname - GL_COLOR_ARRAY_SIZE, v);
	case GL_INDEX_ARRAY_TYPE: case GL_INDEX_ARRAY_STRIDE:
		return array_values(ca.index, pname - GL_INDEX_ARRAY_TYPE + 1, v);
	case GL_TEXTURE_COORD_ARRAY_SIZE: case GL_TEXTURE_COORD_ARRAY_TYPE: case GL_TEXTURE_COORD_ARRAY_STRIDE:
		return array_values(ca.texcoord[ca.client_unit], pname - GL_TEXTURE_COORD_ARRAY_SIZE, v);
	case GL_EDGE_FLAG_ARRAY_STRIDE: ONE(ca.edge_flag.stride);
	case GL_ARRAY_ELEMENT_LOCK_FIRST_EXT: ONE(c->lock_first);
	case GL_ARRAY_ELEMENT_LOCK_COUNT_EXT: ONE(c->lock_count);
	}
#undef ONE
#undef FOUR
	// The names of the 1.2-era features (gl_texture3d.cpp)
	if (const int n = get_compressed_state(pname, v))
		return n;
	bool unit = false;
	const int n = get_tex12_state(c, pname, v, unit);
	if (unit)
		kind = Q_UNIT;
	return n;
}

static void get(Context *c, int f, uint32 pname, uint32 dst)
{
	double v[16];
	int kind;
	const int n = get_values(c, pname, v, kind);
	if (n == 0) {
		Note("unknown query 0x%x", pname);
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (dst == 0 || !readable(dst, n * 8))
		return;
	for (int i = 0; i < n; i++) {
		if (f == F_glGetIntegerv)
			WriteMacInt32(dst + 4 * i, kind == Q_UNIT ? unit_to_int(v[i]) : round_to_int(v[i]));
		else if (f == F_glGetBooleanv)
			WriteMacInt8(dst + i, v[i] != 0);
		else if (f == F_glGetFloatv)
			write_float(dst + 4 * i, (float)v[i]);
		else
			write_double(dst + 8 * i, v[i]);
	}
}

static uint32 on_Get(Context *c, int f, const Arg *a)
{
	get(c, f, a[0].u, a[1].u);
	return 0;
}

static uint32 on_GetPointerv(Context *c, int, const Arg *a)
{
	uint32 p = 0;
	switch (a[0].u) {
	case GL_VERTEX_ARRAY_POINTER: p = c->ca.vertex.ptr; break;
	case GL_COLOR_ARRAY_POINTER: p = c->ca.color.ptr; break;
	case GL_TEXTURE_COORD_ARRAY_POINTER: p = c->ca.texcoord[c->ca.client_unit].ptr; break;
	case GL_NORMAL_ARRAY_POINTER: p = c->ca.normal.ptr; break;
	case GL_INDEX_ARRAY_POINTER: p = c->ca.index.ptr; break;
	case GL_EDGE_FLAG_ARRAY_POINTER: p = c->ca.edge_flag.ptr; break;
	case GL_SECONDARY_COLOR_ARRAY_POINTER_EXT: p = c->ca.secondary.ptr; break;
	case GL_FEEDBACK_BUFFER_POINTER: p = c->rm.feedback_addr; break;
	case GL_SELECTION_BUFFER_POINTER: p = c->rm.select_addr; break;
	default: set_error(c, GL_INVALID_ENUM); return 0;
	}
	if (a[1].u && readable(a[1].u, 4))
		WriteMacInt32(a[1].u, p);
	return 0;
}

// --- The extension string ---

// The extensions Apple's OpenGL 1.2.4 named with its software renderer, in
// its order, and whether each works here: glGetString(GL_EXTENSIONS) names
// those that do. One line each, so that the work on one extension changes
// one line. Extensions Apple's did not name are in the list after this one
// when they are made to their registry texts.
static const struct { const char *name; bool works; } extensions[] = {
	{"GL_APPLE_specular_vector", true},
	{"GL_APPLE_transform_hint", true},			// A hint: kept, and nothing to do
	{"GL_APPLE_packed_pixel", true},			// The packed types of gl_image.h, in every call that takes an image
	{"GL_ARB_transpose_matrix", true},
	{"GL_EXT_clip_volume_hint", true},			// A hint: kept, and nothing to do
	{"GL_EXT_rescale_normal", true},
	{"GL_NV_texgen_reflection", true},
	{"GL_ARB_texture_env_add", true},
	// Differs: Apple's keeps the colour and refuses the constant factors
	// with GL_INVALID_ENUM; here they blend, as the extension says
	{"GL_EXT_blend_color", true},
	// Differs: Apple's applies the blend factors to GL_MIN_EXT and
	// GL_MAX_EXT; the GPU, as the extension says, does not
	{"GL_EXT_blend_minmax", true},
	// Differs: Apple's draws 255 where a subtraction goes below 0; here 0
	{"GL_EXT_blend_subtract", true},
	{"GL_EXT_texture_env_add", true},
	{"GL_EXT_texture_lod_bias", true},
	{"GL_EXT_abgr", true},
	{"GL_EXT_bgra", true},
	{"GL_SGIS_texture_edge_clamp", true},
	// Two units, by the ARB's rules, where the engine draws two (see
	// ExtensionString). Differs: Apple's software renderer keeps each
	// unit's state as the ARB says, and draws without any texture while
	// unit 1 is on (mkglstate.py, suites units2 and units3)
	{"GL_ARB_multitexture", true},
};

// Extensions that Apple's OpenGL 1.2.4 did not name with its software
// renderer, though its library exports their calls (as stubs): named after
// Apple's own, each once it is made as its registry text has it
static const char *const more_extensions[] = {
	"GL_ARB_texture_compression",			// gl_compressed.cpp
	"GL_EXT_texture_compression_s3tc",		// gl_s3tc.h
	"GL_EXT_secondary_color",				// The colour sum: gl_primitive.cpp's emit_more
	"GL_EXT_separate_specular_color",		// gl_light.h; OpenGL 1.2's names have the same values
	"GL_SGIS_texture_lod",					// The base and last levels and the level of detail's range: gl_draw.cpp's sampling()
	// These four have calls that Apple's library does not export
	// (glTexImage3DEXT, glTexSubImage3DEXT, glCopyTexSubImage3DEXT,
	// glDrawRangeElementsEXT): ours exports them after Apple's
	"GL_EXT_texture3D",						// gl_texture3d.cpp
	"GL_EXT_draw_range_elements",			// gl_vertex.cpp; GL_MAX_ELEMENTS_VERTICES and _INDICES
	"GL_EXT_compiled_vertex_array",			// glLockArraysEXT, which Apple's exports: the locked range is transformed once
	"GL_EXT_blend_logic_op",				// glBlendEquation(GL_LOGIC_OP): gl_draw.cpp's logic_on
	"GL_EXT_packed_pixels",					// OpenGL 1.2's packed types have the same values
	// The texture environment as a combiner (gl_draw.cpp's combiner_state),
	// where the engine draws combiners (see ExtensionString). Apple's took
	// GL_COMBINE_EXT and its parameters, named none of these and drew GL_MODULATE.
	"GL_EXT_texture_env_combine",
	"GL_ARB_texture_env_combine",			// GL_SUBTRACT_ARB, and every operand for the third argument
	"GL_ARB_texture_env_dot3",
	"GL_EXT_texture_env_dot3",
	"GL_ARB_texture_env_crossbar",			// GL_TEXTUREn_ARB as a combiner's source
	"GL_ARB_imaging",						// OpenGL 1.2's imaging subset: gl_imaging.cpp, with the blend colour and equation
	"GL_SGI_color_matrix",					// The colour matrix of the subset has the same values
};

std::string ExtensionString()
{
	std::string s;
	for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
		if (!extensions[i].works)
			continue;
		if (units_available() < 2 && strcmp(extensions[i].name, "GL_ARB_multitexture") == 0)
			continue;
		s += std::string(extensions[i].name) + " ";		// A space after each, the last too, as in Apple's string
	}
	for (size_t i = 0; i < sizeof(more_extensions) / sizeof(more_extensions[0]); i++) {
		// The combiners' four only where the engine draws them
		if (!gpu::Combiners() && (strstr(more_extensions[i], "texture_env_combine") || strstr(more_extensions[i], "texture_env_dot3")))
			continue;
		// ...and another unit's texture only where there is another unit
		if (!crossbar_available() && strstr(more_extensions[i], "texture_env_crossbar"))
			continue;
		s += std::string(more_extensions[i]) + " ";
	}
	return s;
}

// --- The other queries ---

// The values of a query go out as floats, as doubles, or as integers. As
// integers (6.1.2, which is for these queries as for glGetIntegerv):
// rounded to the nearest (Q_ROUND), or a colour's scale (Q_COLOR), or an
// integer or enumerated value as it is (Q_INT).
enum { Q_ROUND = 16, Q_COLOR };

static int32 float_to_int(float v, int kind)
{
	return kind == Q_COLOR ? unit_to_int(v) : kind == Q_INT ? (int32)v : round_to_int(v);
}

// Writes n values of a query whose call is the float (type 'f'), integer
// ('i') or double ('d') variant
static void put_values(uint32 dst, const float *v, int n, char type, int kind)
{
	if (dst == 0 || !readable(dst, n * (type == 'd' ? 8 : 4)))
		return;
	for (int i = 0; i < n; i++) {
		if (type == 'f')
			write_float(dst + 4 * i, v[i]);
		else if (type == 'd')
			write_double(dst + 8 * i, v[i]);
		else
			WriteMacInt32(dst + 4 * i, float_to_int(v[i], kind));
	}
}

static uint32 on_GetLight(Context *c, int f, const Arg *a)
{
	const light::Light &l = c->a.lit.light[a[0].u - GL_LIGHT0];
	const char type = f == F_glGetLightfv ? 'f' : 'i';
	switch (a[1].u) {
	case GL_AMBIENT: put_values(a[2].u, l.ambient, 4, type, Q_COLOR); break;
	case GL_DIFFUSE: put_values(a[2].u, l.diffuse, 4, type, Q_COLOR); break;
	case GL_SPECULAR: put_values(a[2].u, l.specular, 4, type, Q_COLOR); break;
	case GL_POSITION: put_values(a[2].u, l.pos, 4, type, Q_ROUND); break;
	case GL_SPOT_DIRECTION: put_values(a[2].u, l.dir, 3, type, Q_ROUND); break;
	case GL_SPOT_EXPONENT: put_values(a[2].u, &l.exponent, 1, type, Q_ROUND); break;
	case GL_SPOT_CUTOFF: put_values(a[2].u, &l.cutoff, 1, type, Q_ROUND); break;
	case GL_CONSTANT_ATTENUATION: put_values(a[2].u, &l.kc, 1, type, Q_ROUND); break;
	case GL_LINEAR_ATTENUATION: put_values(a[2].u, &l.kl, 1, type, Q_ROUND); break;
	case GL_QUADRATIC_ATTENUATION: put_values(a[2].u, &l.kq, 1, type, Q_ROUND); break;
	}
	return 0;
}

static uint32 on_GetMaterial(Context *c, int f, const Arg *a)
{
	const light::Material &m = a[0].u == GL_FRONT ? c->a.lit.front : c->a.lit.back;
	const char type = f == F_glGetMaterialfv ? 'f' : 'i';
	switch (a[1].u) {
	case GL_AMBIENT: put_values(a[2].u, m.ambient, 4, type, Q_COLOR); break;
	case GL_DIFFUSE: put_values(a[2].u, m.diffuse, 4, type, Q_COLOR); break;
	case GL_SPECULAR: put_values(a[2].u, m.specular, 4, type, Q_COLOR); break;
	case GL_EMISSION: put_values(a[2].u, m.emission, 4, type, Q_COLOR); break;
	case GL_SHININESS: put_values(a[2].u, &m.shininess, 1, type, Q_ROUND); break;
	case GL_COLOR_INDEXES: {
		put_values(a[2].u, c->a.k.color_indexes[a[0].u == GL_BACK], 3, type, Q_ROUND);
		break;
	}
	}
	return 0;
}

static uint32 on_GetTexGen(Context *c, int f, const Arg *a)
{
	const TexGen &g = c->a.tu[c->active_unit].texgen[a[0].u - GL_S];
	const char type = f == F_glGetTexGenfv ? 'f' : f == F_glGetTexGendv ? 'd' : 'i';
	const float mode = (float)g.mode;
	switch (a[1].u) {
	case GL_TEXTURE_GEN_MODE: put_values(a[2].u, &mode, 1, type, Q_INT); break;
	case GL_OBJECT_PLANE: put_values(a[2].u, g.object_plane, 4, type, Q_ROUND); break;
	case GL_EYE_PLANE: put_values(a[2].u, g.eye_plane, 4, type, Q_ROUND); break;
	}
	return 0;
}

static uint32 on_GetTexEnv(Context *c, int f, const Arg *a)
{
	const TexUnit &u = c->a.tu[c->active_unit];
	const char type = f == F_glGetTexEnvfv ? 'f' : 'i';
	const float mode = (float)u.env_mode;
	if (a[0].u == GL_TEXTURE_FILTER_CONTROL_EXT)
		put_values(a[2].u, &u.lod_bias, 1, type, Q_ROUND);
	else if (a[1].u == GL_TEXTURE_ENV_MODE)
		put_values(a[2].u, &mode, 1, type, Q_INT);
	else if (a[1].u == GL_TEXTURE_ENV_COLOR)
		put_values(a[2].u, u.env_color, 4, type, Q_COLOR);
	else {
		// One of the combiner's values: a name, or a scale
		bool scale;
		const void *slot = combine_slot(const_cast<TexUnit &>(u), a[1].u, scale);
		const float v = !slot ? 0 : scale ? *(const float *)slot : (float)*(const uint32 *)slot;
		put_values(a[2].u, &v, 1, type, scale ? Q_ROUND : Q_INT);
	}
	return 0;
}

static uint32 on_GetTexParameter(Context *c, int f, const Arg *a)
{
	static const Texture fresh;		// A proxy's parameters are a new texture's
	const bool proxy = a[0].u == GL_PROXY_TEXTURE_1D || a[0].u == GL_PROXY_TEXTURE_2D;
	const Texture &t = proxy ? fresh : target_texture(c, a[0].u);
	const char type = f == F_glGetTexParameterfv ? 'f' : 'i';
	float v = 0;
	switch (a[1].u) {
	case GL_TEXTURE_MIN_FILTER: v = (float)t.min_filter; break;
	case GL_TEXTURE_MAG_FILTER: v = (float)t.mag_filter; break;
	case GL_TEXTURE_WRAP_S: v = (float)t.wrap_s; break;
	case GL_TEXTURE_WRAP_T: v = (float)t.wrap_t; break;
	case GL_TEXTURE_WRAP_R: v = (float)t.wrap_r; break;
	case GL_TEXTURE_BASE_LEVEL: v = (float)t.base_level; break;
	case GL_TEXTURE_MAX_LEVEL: v = (float)t.max_level; break;
	case GL_TEXTURE_MIN_LOD: put_values(a[2].u, &t.min_lod, 1, type, Q_ROUND); return 0;
	case GL_TEXTURE_MAX_LOD: put_values(a[2].u, &t.max_lod, 1, type, Q_ROUND); return 0;
	case GL_TEXTURE_PRIORITY: put_values(a[2].u, &t.priority, 1, type, Q_ROUND); return 0;
	case GL_TEXTURE_RESIDENT: v = 1; break;		// Every texture is kept where it is drawn from (3.8.8)
	case GL_TEXTURE_MAX_ANISOTROPY_EXT: v = t.max_anisotropy; break;
	case GL_TEXTURE_BORDER_COLOR: put_values(a[2].u, t.border_color, 4, type, Q_COLOR); return 0;
	}
	put_values(a[2].u, &v, 1, type, Q_INT);
	return 0;
}

// The bits of each component are 8 for the components the internal
// format has, as Apple's software renderer gives them
static uint32 on_GetTexLevelParameter(Context *c, int f, const Arg *a)
{
	const uint32 target = a[0].u, pname = a[2].u;
	const int32 level = (int32)a[1].u;
	const char type = f == F_glGetTexLevelParameterfv ? 'f' : 'i';
	if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D && target != GL_PROXY_TEXTURE_1D && target != GL_PROXY_TEXTURE_2D
			&& target != GL_TEXTURE_3D && target != GL_PROXY_TEXTURE_3D) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	// A level never given has no size and the internal format 1; a proxy
	// never given, or one that could not be, has all zeros
	ProxyLevel l;
	if (target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_3D)
		l = c->proxy[target == GL_PROXY_TEXTURE_3D ? 2 : target == GL_PROXY_TEXTURE_2D][level];
	else {
		const Texture &t = target_texture(c, target);
		l.w = t.level_w[level];
		l.h = t.level_h[level];
		l.d = t.level_d[level];
		l.compressed = t.level_compressed[level];
		l.csize = t.level_csize[level];
		l.border = t.level_border[level];
		l.internal = l.w ? t.level_internal[level] : 1;
	}
	const uint32 base = l.w ? texture_base_format(l.internal) : 0;
	float v;
	switch (pname) {
	case GL_TEXTURE_WIDTH: v = (float)l.w; break;
	case GL_TEXTURE_HEIGHT: v = (float)l.h; break;
	// OpenGL 1.2 (6.1.3): 1D and 2D images are one texel deep
	case GL_TEXTURE_DEPTH:
		v = (float)(target == GL_TEXTURE_3D || target == GL_PROXY_TEXTURE_3D ? l.d : l.w ? 1 : 0);
		break;
	// ARB_texture_compression: whether the level is kept compressed, and its size then
	case GL_TEXTURE_COMPRESSED_ARB: v = l.compressed ? 1.0f : 0.0f; break;
	case GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB:
		if (!l.compressed || target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_3D) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		v = (float)l.csize;
		break;
	case GL_TEXTURE_INTERNAL_FORMAT: v = (float)l.internal; break;
	case GL_TEXTURE_BORDER: v = (float)l.border; break;
	case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE: case GL_TEXTURE_BLUE_SIZE:
		v = base == GL_RGB || base == GL_RGBA ? 8 : 0; break;
	case GL_TEXTURE_ALPHA_SIZE: v = base == GL_RGBA || base == GL_LUMINANCE_ALPHA || base == GL_ALPHA ? 8 : 0; break;
	case GL_TEXTURE_LUMINANCE_SIZE: v = base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA ? 8 : 0; break;
	case GL_TEXTURE_INTENSITY_SIZE: v = base == GL_INTENSITY ? 8 : 0; break;
	default:
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	put_values(a[3].u, &v, 1, type, Q_INT);
	return 0;
}

// glGetString: the strings are in guest memory, which is opengl.cpp's. Here
// only whether there is one: not for another name, and (ContextCall) not
// between glBegin and glEnd.
static uint32 on_GetString(Context *c, int, const Arg *a)
{
	if (a[0].u < 0x1f00 || a[0].u > 0x1f03) {		// GL_VENDOR to GL_EXTENSIONS
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	return 1;
}

const CallEntry query_calls[] = {
	{F_glGetString, on_GetString},
	{F_glGetIntegerv, on_Get},
	{F_glGetBooleanv, on_Get},
	{F_glGetFloatv, on_Get},
	{F_glGetDoublev, on_Get},
	{F_glGetPointerv, on_GetPointerv},
	{F_glGetLightfv, on_GetLight},
	{F_glGetLightiv, on_GetLight},
	{F_glGetMaterialfv, on_GetMaterial},
	{F_glGetMaterialiv, on_GetMaterial},
	{F_glGetTexGendv, on_GetTexGen},
	{F_glGetTexGenfv, on_GetTexGen},
	{F_glGetTexGeniv, on_GetTexGen},
	{F_glGetTexEnvfv, on_GetTexEnv},
	{F_glGetTexEnviv, on_GetTexEnv},
	{F_glGetTexParameterfv, on_GetTexParameter},
	{F_glGetTexParameteriv, on_GetTexParameter},
	{F_glGetTexLevelParameterfv, on_GetTexLevelParameter},
	{F_glGetTexLevelParameteriv, on_GetTexLevelParameter},
	{-1, NULL}
};

}	// namespace gl
