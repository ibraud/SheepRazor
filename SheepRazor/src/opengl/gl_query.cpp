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

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

// --- Queries ---

// Whether a capability is on: GL_TEXTURE_2D is per unit
bool capability(const Context *c, uint32 cap)
{
	if (cap == GL_TEXTURE_2D)
		return c->a.tu[c->active_unit].texture_2d;
	return c->a.enabled.count(cap) != 0;
}

// Values of a glGet query, and whether they are colours (which glGetIntegerv
// scales). Returns how many, or 0 for a name we do not know.
static int get_values(Context *c, uint32 pname, double *v, bool &is_color)
{
	const Format &f = c->format;
	const Attribs &a = c->a;
	const uint32 sbits = c->stencil_ok ? 0xff : 0;		// The stencil bits the target has
	const int color_bits = f.color == 16 ? 5 : 8;
	is_color = false;
	switch (pname) {
	case GL_MAX_TEXTURE_SIZE: v[0] = MAX_TEXTURE_SIZE; return 1;
	case GL_MAX_LIGHTS: v[0] = 8; return 1;
	case GL_FOG_MODE: v[0] = a.fog_mode; return 1;
	case GL_FOG_DENSITY: v[0] = a.fog_density; return 1;
	case GL_FOG_START: v[0] = a.fog_start; return 1;
	case GL_FOG_END: v[0] = a.fog_end; return 1;
	case GL_FOG_COLOR:
		for (int i = 0; i < 4; i++)
			v[i] = a.fog_color[i];
		is_color = true;
		return 4;
	case GL_MAX_CLIP_PLANES: v[0] = 6; return 1;
	case GL_MAX_EVAL_ORDER: v[0] = 8; return 1;
	case GL_MAX_LIST_NESTING: v[0] = 64; return 1;
	case GL_MAX_PIXEL_MAP_TABLE: v[0] = 256; return 1;
	case GL_MAX_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = STACK_DEPTH[0]; return 1;
	case GL_MAX_NAME_STACK_DEPTH: v[0] = 64; return 1;
	case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = STACK_DEPTH[1]; return 1;
	case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = STACK_DEPTH[2]; return 1;
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: v[0] = units_available(); return 1;
	case GL_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->active_unit; return 1;
	case GL_CLIENT_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->ca.client_unit; return 1;
	case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
	case GL_INDEX_BITS: v[0] = 0; return 1;
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = color_bits; return 1;
	case GL_ALPHA_BITS: v[0] = f.alpha; return 1;
	case GL_DEPTH_BITS: v[0] = f.depth; return 1;
	case GL_STENCIL_BITS: v[0] = c->stencil_ok ? f.stencil : 0; return 1;
	case GL_STENCIL_CLEAR_VALUE: v[0] = (uint8)a.clear_stencil & sbits; return 1;
	case GL_STENCIL_FUNC: v[0] = a.stencil_func; return 1;
	case GL_STENCIL_VALUE_MASK: v[0] = a.stencil_value_mask & sbits; return 1;
	case GL_STENCIL_REF: v[0] = a.stencil_ref; return 1;
	case GL_STENCIL_FAIL: v[0] = a.stencil_fail; return 1;
	case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = a.stencil_zfail; return 1;
	case GL_STENCIL_PASS_DEPTH_PASS: v[0] = a.stencil_zpass; return 1;
	case GL_STENCIL_WRITEMASK: v[0] = a.stencil_writemask & sbits; return 1;
	case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
		v[0] = 0; return 1;
	case GL_AUX_BUFFERS: v[0] = 0; return 1;
	case GL_RGBA_MODE: v[0] = 1; return 1;
	case GL_DOUBLEBUFFER: v[0] = f.double_buffer; return 1;
	case GL_STEREO: v[0] = 0; return 1;
	case GL_VIEWPORT: for (int i = 0; i < 4; i++) v[i] = a.viewport[i]; return 4;
	case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) v[i] = a.scissor_box[i]; return 4;
	case GL_DEPTH_RANGE: v[0] = a.depth_near; v[1] = a.depth_far; return 2;
	case GL_MATRIX_MODE: v[0] = GL_MODELVIEW + c->matrix_mode; return 1;
	case GL_MODELVIEW_MATRIX: case GL_PROJECTION_MATRIX: case GL_TEXTURE_MATRIX: {
		const Matrix &m = c->stacks[stack_index(c, pname - GL_MODELVIEW_MATRIX)].back();
		for (int i = 0; i < 16; i++)
			v[i] = m.m[i];
		return 16;
	}
	case GL_MODELVIEW_STACK_DEPTH: case GL_PROJECTION_STACK_DEPTH: case GL_TEXTURE_STACK_DEPTH:
		v[0] = (double)c->stacks[stack_index(c, pname - GL_MODELVIEW_STACK_DEPTH)].size(); return 1;
	case GL_CURRENT_COLOR: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.color[i]; return 4;
	case GL_CURRENT_TEXTURE_COORDS: for (int i = 0; i < 4; i++) v[i] = a.tu[c->active_unit].texcoord[i]; return 4;
	case GL_COLOR_CLEAR_VALUE: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.clear_color[i]; return 4;
	case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; i++) v[i] = a.color_mask[i]; return 4;
	case GL_DEPTH_CLEAR_VALUE: v[0] = a.clear_depth; return 1;
	case GL_DEPTH_FUNC: v[0] = a.depth_func; return 1;
	case GL_DEPTH_WRITEMASK: v[0] = a.depth_mask; return 1;
	case GL_BLEND_SRC: v[0] = a.blend_src; return 1;
	case GL_BLEND_DST: v[0] = a.blend_dst; return 1;
	case GL_ALPHA_TEST_FUNC: v[0] = a.alpha_func; return 1;
	case GL_ALPHA_TEST_REF: v[0] = a.alpha_ref; return 1;
	case GL_CULL_FACE_MODE: v[0] = a.cull_mode; return 1;
	case GL_FRONT_FACE: v[0] = a.front_face; return 1;
	case GL_SHADE_MODEL: v[0] = a.shade_model; return 1;
	case GL_POLYGON_MODE: v[0] = a.polygon_mode[0]; v[1] = a.polygon_mode[1]; return 2;
	case GL_POLYGON_OFFSET_FACTOR: v[0] = a.offset_factor; return 1;
	case GL_POLYGON_OFFSET_UNITS: v[0] = a.offset_units; return 1;
	case GL_LINE_WIDTH: v[0] = a.line_width; return 1;
	case GL_POINT_SIZE: v[0] = a.point_size; return 1;
	case GL_DRAW_BUFFER: v[0] = a.draw_buffer; return 1;
	case GL_READ_BUFFER: v[0] = a.read_buffer; return 1;
	case GL_TEXTURE_BINDING_2D: v[0] = a.tu[c->active_unit].bound_2d; return 1;
	case GL_TEXTURE_BINDING_1D: v[0] = 0; return 1;
	case GL_UNPACK_SWAP_BYTES: v[0] = c->ca.unpack_swap; return 1;
	case GL_UNPACK_LSB_FIRST: v[0] = c->ca.unpack_lsb; return 1;
	case GL_UNPACK_ALIGNMENT: v[0] = c->ca.unpack_alignment; return 1;
	case GL_UNPACK_ROW_LENGTH: v[0] = c->ca.unpack_row_length; return 1;
	case GL_UNPACK_SKIP_ROWS: v[0] = c->ca.unpack_skip_rows; return 1;
	case GL_UNPACK_SKIP_PIXELS: v[0] = c->ca.unpack_skip_pixels; return 1;
	case GL_PACK_SWAP_BYTES: v[0] = c->ca.pack_swap; return 1;
	case GL_PACK_LSB_FIRST: v[0] = c->ca.pack_lsb; return 1;
	case GL_PACK_ALIGNMENT: v[0] = c->ca.pack_alignment; return 1;
	case GL_PACK_ROW_LENGTH: v[0] = c->ca.pack_row_length; return 1;
	case GL_PACK_SKIP_ROWS: v[0] = c->ca.pack_skip_rows; return 1;
	case GL_PACK_SKIP_PIXELS: v[0] = c->ca.pack_skip_pixels; return 1;
	}
	// Capabilities read as booleans
	if (pname == GL_DEPTH_TEST || pname == GL_BLEND || pname == GL_ALPHA_TEST || pname == GL_CULL_FACE
		|| pname == GL_TEXTURE_2D || pname == GL_SCISSOR_TEST || pname == GL_LIGHTING || pname == GL_FOG
		|| pname == GL_STENCIL_TEST || pname == GL_POLYGON_OFFSET_FILL || (pname >= GL_VERTEX_ARRAY && pname <= GL_EDGE_FLAG_ARRAY)
		|| (pname >= GL_TEXTURE_GEN_S && pname <= GL_TEXTURE_GEN_Q)) {
		v[0] = capability(c, pname) ? 1 : 0;
		return 1;
	}
	return 0;
}

static void get(Context *c, int f, uint32 pname, uint32 dst)
{
	double v[16];
	bool is_color;
	const int n = get_values(c, pname, v, is_color);
	if (n == 0) {
		Note("unknown query 0x%x", pname);
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (dst == 0 || !readable(dst, n * 8))
		return;
	for (int i = 0; i < n; i++) {
		if (f == F_glGetIntegerv) {
			int32 x = is_color ? (int32)(v[i] * 2147483647.0) : (int32)floor(v[i] + 0.5);
			WriteMacInt32(dst + 4 * i, x);
		} else if (f == F_glGetBooleanv)
			WriteMacInt8(dst + i, v[i] != 0);
		else if (f == F_glGetFloatv) {
			float x = (float)v[i];
			uint32 bits;
			memcpy(&bits, &x, 4);
			WriteMacInt32(dst + 4 * i, bits);
		} else {
			uint64 bits;
			memcpy(&bits, &v[i], 8);
			WriteMacInt32(dst + 8 * i, (uint32)(bits >> 32));
			WriteMacInt32(dst + 8 * i + 4, (uint32)bits);
		}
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
	}
	if (a[1].u && readable(a[1].u, 4))
		WriteMacInt32(a[1].u, p);
	return 0;
}

const CallEntry query_calls[] = {
	{F_glGetIntegerv, on_Get},
	{F_glGetBooleanv, on_Get},
	{F_glGetFloatv, on_Get},
	{F_glGetDoublev, on_Get},
	{F_glGetPointerv, on_GetPointerv},
	{-1, NULL}
};

}	// namespace gl
