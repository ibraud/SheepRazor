/*
 *  gl_attrib.cpp - The attribute stacks, and the state that is only kept
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  glPushAttrib keeps the whole state and the mask, and glPopAttrib puts
 *  back the groups the mask names. The groups are OpenGL 1.1's, with the
 *  state of Apple's extensions where Apple's OpenGL 1.2.4 was seen to put
 *  it (tools/gl/mkgloracle.py).
 *
 *  The state that drawing does not use (struct Kept: hints, stipples, the
 *  logic op, colour index values, the accumulation clear colour, pixel
 *  transfer, the blend colour and equation) is set here, checked by
 *  gl_check.cpp before it arrives, and read back by gl_query.cpp.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

#include <math.h>

namespace gl {

// --- The attribute groups ---

enum {
	CURRENT_BIT = 0x1, POINT_BIT = 0x2, LINE_BIT = 0x4, POLYGON_BIT = 0x8, POLYGON_STIPPLE_BIT = 0x10,
	PIXEL_MODE_BIT = 0x20, LIGHTING_BIT = 0x40, FOG_BIT = 0x80, DEPTH_BUFFER_BIT = 0x100, ACCUM_BUFFER_BIT = 0x200,
	STENCIL_BUFFER_BIT = 0x400, VIEWPORT_BIT = 0x800, TRANSFORM_BIT = 0x1000, ENABLE_BIT = 0x2000,
	COLOR_BUFFER_BIT = 0x4000, HINT_BIT = 0x8000, EVAL_BIT = 0x10000, LIST_BIT = 0x20000, TEXTURE_BIT = 0x40000,
	SCISSOR_BIT = 0x80000
};

// The capabilities kept in Attribs::enabled, and the group each belongs to
// besides GL_ENABLE_BIT. Those of the texture units are in TexUnit.
static const struct { uint32 cap, count, group; } cap_groups[] = {
	{GL_POINT_SMOOTH, 1, POINT_BIT}, {GL_LINE_SMOOTH, 1, LINE_BIT}, {GL_LINE_STIPPLE, 1, LINE_BIT},
	{GL_POLYGON_SMOOTH, 1, POLYGON_BIT}, {GL_POLYGON_STIPPLE, 1, POLYGON_BIT}, {GL_CULL_FACE, 1, POLYGON_BIT},
	{GL_POLYGON_OFFSET_POINT, 1, POLYGON_BIT}, {GL_POLYGON_OFFSET_LINE, 1, POLYGON_BIT},
	{GL_POLYGON_OFFSET_FILL, 1, POLYGON_BIT}, {GL_LIGHTING, 1, LIGHTING_BIT}, {GL_COLOR_MATERIAL, 1, LIGHTING_BIT},
	{GL_LIGHT0, light::LIGHTS, LIGHTING_BIT}, {GL_FOG, 1, FOG_BIT}, {GL_DEPTH_TEST, 1, DEPTH_BUFFER_BIT},
	{GL_STENCIL_TEST, 1, STENCIL_BUFFER_BIT}, {GL_NORMALIZE, 1, TRANSFORM_BIT},
	{GL_RESCALE_NORMAL_EXT, 1, TRANSFORM_BIT}, {GL_CLIP_PLANE0, 6, TRANSFORM_BIT},
	{GL_ALPHA_TEST, 1, COLOR_BUFFER_BIT}, {GL_BLEND, 1, COLOR_BUFFER_BIT}, {GL_DITHER, 1, COLOR_BUFFER_BIT},
	{GL_INDEX_LOGIC_OP, 1, COLOR_BUFFER_BIT}, {GL_COLOR_LOGIC_OP, 1, COLOR_BUFFER_BIT},
	{GL_AUTO_NORMAL, 1, EVAL_BIT}, {GL_MAP1_COLOR_4, 9, EVAL_BIT}, {GL_MAP2_COLOR_4, 9, EVAL_BIT},
	{GL_SCISSOR_TEST, 1, SCISSOR_BIT}
};

// The flags drawing reads, from the capabilities
static void sync_flags(Attribs &a)
{
	const std::set<uint32> &e = a.enabled;
	a.depth_test = e.count(GL_DEPTH_TEST) != 0;
	a.stencil_test = e.count(GL_STENCIL_TEST) != 0;
	a.blend = e.count(GL_BLEND) != 0;
	a.alpha_test = e.count(GL_ALPHA_TEST) != 0;
	a.cull = e.count(GL_CULL_FACE) != 0;
	a.scissor_test = e.count(GL_SCISSOR_TEST) != 0;
	a.offset_fill = e.count(GL_POLYGON_OFFSET_FILL) != 0;
	a.offset_line = e.count(GL_POLYGON_OFFSET_LINE) != 0;
	a.offset_point = e.count(GL_POLYGON_OFFSET_POINT) != 0;
	a.lit.lighting = e.count(GL_LIGHTING) != 0;
	a.normalize = e.count(GL_NORMALIZE) != 0;
	a.lit.colour_material = e.count(GL_COLOR_MATERIAL) != 0;
	a.fog = e.count(GL_FOG) != 0;
	for (int i = 0; i < 6; i++)
		a.clip_on[i] = e.count(GL_CLIP_PLANE0 + i) != 0;
	for (int i = 0; i < light::LIGHTS; i++)
		a.lit.light[i].on = e.count(GL_LIGHT0 + i) != 0;
}

#define COPY(field) memcpy(&a.field, &o.field, sizeof(a.field))

// Puts back the groups of s.mask
static void restore(Context *c, const SavedAttribs &s)
{
	Attribs &a = c->a;
	const Attribs &o = s.a;
	const uint32 m = s.mask;
	if (m & CURRENT_BIT) {
		COPY(color); COPY(normal); COPY(raster_valid); COPY(raster_pos); COPY(raster_color);
		COPY(k.index); COPY(k.edge_flag); COPY(k.raster_index); COPY(k.raster_texcoord);
		COPY(k.raster_distance); COPY(k.raster_w);
		for (int i = 0; i < MAX_UNITS; i++)
			COPY(tu[i].texcoord);
	}
	if (m & POINT_BIT)
		COPY(point_size);
	if (m & LINE_BIT) {
		COPY(line_width); COPY(k.line_stipple_pattern); COPY(k.line_stipple_repeat);
	}
	if (m & POLYGON_BIT) {
		COPY(cull_mode); COPY(front_face); COPY(polygon_mode); COPY(offset_factor); COPY(offset_units);
	}
	if (m & POLYGON_STIPPLE_BIT)
		COPY(k.polygon_stipple);
	if (m & PIXEL_MODE_BIT) {
		COPY(read_buffer); COPY(zoom); COPY(k.map_color); COPY(k.map_stencil); COPY(k.index_shift);
		COPY(k.index_offset); COPY(k.scale); COPY(k.bias); COPY(k.depth_scale); COPY(k.depth_bias);
	}
	if (m & LIGHTING_BIT) {
		a.lit = o.lit;
		COPY(shade_model); COPY(k.specular_vector); a.lit.specular_vector = a.k.specular_vector; COPY(k.color_indexes);
	}
	if (m & FOG_BIT) {
		COPY(fog_mode); COPY(fog_density); COPY(fog_start); COPY(fog_end); COPY(fog_color); COPY(k.fog_index);
	}
	if (m & DEPTH_BUFFER_BIT) {
		COPY(depth_func); COPY(depth_mask); COPY(clear_depth);
	}
	if (m & ACCUM_BUFFER_BIT)
		COPY(k.accum_clear);
	if (m & STENCIL_BUFFER_BIT) {
		COPY(stencil_func); COPY(stencil_ref); COPY(stencil_value_mask); COPY(stencil_fail); COPY(stencil_zfail);
		COPY(stencil_zpass); COPY(stencil_writemask); COPY(clear_stencil);
	}
	if (m & VIEWPORT_BIT) {
		COPY(viewport); COPY(depth_near); COPY(depth_far);
	}
	if (m & TRANSFORM_BIT) {
		COPY(clip_plane);
		c->matrix_mode = s.matrix_mode;
	}
	if (m & COLOR_BUFFER_BIT) {
		COPY(alpha_func); COPY(alpha_ref); COPY(blend_src); COPY(blend_dst); COPY(draw_buffer); COPY(color_mask);
		COPY(clear_color); COPY(k.blend_color); COPY(k.blend_equation); COPY(k.logic_op); COPY(k.index_mask);
		COPY(k.clear_index);
	}
	if (m & HINT_BIT)
		COPY(k.hint);
	if (m & EVAL_BIT) {
		COPY(k.grid1); COPY(k.grid1_n); COPY(k.grid2); COPY(k.grid2_n);
	}
	if (m & LIST_BIT)
		c->list_base = s.list_base;
	if (m & SCISSOR_BIT)
		COPY(scissor_box);

	// The capabilities of the groups, and all of them under GL_ENABLE_BIT
	for (size_t g = 0; g < sizeof(cap_groups) / sizeof(cap_groups[0]); g++) {
		if (!((cap_groups[g].group | ENABLE_BIT) & m))
			continue;
		for (uint32 i = 0; i < cap_groups[g].count; i++) {
			const uint32 cap = cap_groups[g].cap + i;
			if (o.enabled.count(cap))
				a.enabled.insert(cap);
			else
				a.enabled.erase(cap);
		}
	}
	sync_flags(a);

	// The texture units: under GL_ENABLE_BIT their enables only
	for (int i = 0; i < MAX_UNITS; i++) {
		TexUnit &t = a.tu[i];
		const TexUnit &ot = o.tu[i];
		if (m & (TEXTURE_BIT | ENABLE_BIT)) {
			t.texture_1d = ot.texture_1d;
			t.texture_2d = ot.texture_2d;
			for (int k = 0; k < 4; k++)
				t.texgen[k].on = ot.texgen[k].on;
		}
		if (!(m & TEXTURE_BIT))
			continue;
		t.bound_1d = ot.bound_1d;
		t.bound_2d = ot.bound_2d;
		memcpy(t.texcoord, ot.texcoord, sizeof(t.texcoord));	// With the texture group too, in Apple's
		t.env_mode = ot.env_mode;
		t.lod_bias = ot.lod_bias;
		memcpy(t.env_color, ot.env_color, sizeof(t.env_color));
		for (int k = 0; k < 4; k++)
			t.texgen[k] = ot.texgen[k];
		// The parameters of the textures that were bound, if they are still there
		for (int d = 0; d < 2; d++)
			if (Texture *tex = find_texture(c, d ? ot.bound_2d : ot.bound_1d)) {
				const SavedAttribs::TexParams &p = s.tex[i][d];
				tex->min_filter = p.min_filter;
				tex->mag_filter = p.mag_filter;
				tex->wrap_s = p.wrap_s;
				tex->wrap_t = p.wrap_t;
				tex->priority = p.priority;
				memcpy(tex->border_color, p.border_color, sizeof(p.border_color));
			}
	}
	if (m & TEXTURE_BIT)
		c->active_unit = s.active_unit;
}

#undef COPY

// The state as it is, for the groups of mask
static void save(Context *c, uint32 mask, SavedAttribs &s)
{
	s.a = c->a;
	s.mask = mask;
	s.matrix_mode = c->matrix_mode;
	s.list_base = c->list_base;
	s.active_unit = c->active_unit;
	memset(s.tex, 0, sizeof(s.tex));
	if (s.mask & TEXTURE_BIT)
		for (int i = 0; i < MAX_UNITS; i++)
			for (int d = 0; d < 2; d++)
				if (const Texture *tex = find_texture(c, d ? c->a.tu[i].bound_2d : c->a.tu[i].bound_1d)) {
					SavedAttribs::TexParams &p = s.tex[i][d];
					p.min_filter = tex->min_filter;
					p.mag_filter = tex->mag_filter;
					p.wrap_s = tex->wrap_s;
					p.wrap_t = tex->wrap_t;
					p.priority = tex->priority;
					memcpy(p.border_color, tex->border_color, sizeof(p.border_color));
				}
}

static uint32 on_PushAttrib(Context *c, int, const Arg *a)
{
	if (c->attrib_stack.size() >= ATTRIB_DEPTH) {
		set_error(c, GL_STACK_OVERFLOW);
		return 0;
	}
	c->attrib_stack.push_back(SavedAttribs());
	save(c, a[0].u, c->attrib_stack.back());
	return 0;
}

static uint32 on_PopAttrib(Context *c, int, const Arg *)
{
	if (c->attrib_stack.empty()) {
		set_error(c, GL_STACK_UNDERFLOW);
		return 0;
	}
	restore(c, c->attrib_stack.back());
	c->attrib_stack.pop_back();
	return 0;
}

}	// namespace gl

void gl::ContextCopy(Context *dst, const Context *src)
{
	SavedAttribs s;
	save(const_cast<Context *>(src), 0xffffffff, s);
	restore(dst, s);
}

namespace gl {

static uint32 on_PushClientAttrib(Context *c, int, const Arg *a)
{
	if (c->client_attrib_stack.size() >= ATTRIB_DEPTH) {
		set_error(c, GL_STACK_OVERFLOW);
		return 0;
	}
	SavedClientAttribs s;
	s.ca = c->ca;
	s.mask = a[0].u;
	s.lock_first = c->lock_first;
	s.lock_count = c->lock_count;
	c->client_attrib_stack.push_back(s);
	return 0;
}

static uint32 on_PopClientAttrib(Context *c, int, const Arg *)
{
	if (c->client_attrib_stack.empty()) {
		set_error(c, GL_STACK_UNDERFLOW);
		return 0;
	}
	const SavedClientAttribs &s = c->client_attrib_stack.back();
	ClientAttribs &ca = c->ca;
	const ClientAttribs &o = s.ca;
	if (s.mask & 1) {		// GL_CLIENT_PIXEL_STORE_BIT
		ca.unpack_alignment = o.unpack_alignment; ca.unpack_row_length = o.unpack_row_length;
		ca.unpack_skip_rows = o.unpack_skip_rows; ca.unpack_skip_pixels = o.unpack_skip_pixels;
		ca.pack_alignment = o.pack_alignment; ca.pack_row_length = o.pack_row_length;
		ca.pack_skip_rows = o.pack_skip_rows; ca.pack_skip_pixels = o.pack_skip_pixels;
		ca.unpack_swap = o.unpack_swap; ca.pack_swap = o.pack_swap;
		ca.unpack_lsb = o.unpack_lsb; ca.pack_lsb = o.pack_lsb;
	}
	if (s.mask & 2) {		// GL_CLIENT_VERTEX_ARRAY_BIT
		ca.vertex = o.vertex; ca.color = o.color; ca.normal = o.normal; ca.index = o.index;
		ca.edge_flag = o.edge_flag;
		for (int i = 0; i < MAX_UNITS; i++)
			ca.texcoord[i] = o.texcoord[i];
		ca.client_unit = o.client_unit;
		if (c->lock_first != s.lock_first || c->lock_count != s.lock_count) {
			c->lock_first = s.lock_first;
			c->lock_count = s.lock_count;
			c->lock_cache.resize(c->lock_count);
			c->lock_serial.assign(c->lock_count, 0);
		}
	}
	c->client_attrib_stack.pop_back();
	return 0;
}


// --- State that is only kept ---

static uint32 on_Hint(Context *c, int, const Arg *a)
{
	const uint32 target = a[0].u;
	const int i = target == GL_TRANSFORM_HINT_APPLE ? 5 : target == GL_CLIP_VOLUME_CLIPPING_HINT_EXT ? 6
		: (int)(target - GL_PERSPECTIVE_CORRECTION_HINT);
	c->a.k.hint[i] = a[1].u;
	return 0;
}

static uint32 on_LineStipple(Context *c, int, const Arg *a)
{
	// The factor is kept as given, as Apple's is; the pattern is 16 bits
	c->a.k.line_stipple_repeat = (int32)a[0].u;
	c->a.k.line_stipple_pattern = a[1].u & 0xffff;
	return 0;
}

static uint8 reverse_bits(uint8 b)
{
	b = (uint8)((b & 0xf0) >> 4 | (b & 0x0f) << 4);
	b = (uint8)((b & 0xcc) >> 2 | (b & 0x33) << 2);
	return (uint8)((b & 0xaa) >> 1 | (b & 0x55) << 1);
}

// The stipple is 32 rows of 32 bits. Of the pixel storage, the bit order
// is followed.
static uint32 on_PolygonStipple(Context *c, int, const Arg *a)
{
	if (a[0].u == 0 || !readable(a[0].u, 128))
		return 0;
	const uint8 *p = host_addr(a[0].u);
	for (int i = 0; i < 128; i++)
		c->a.k.polygon_stipple[i] = c->ca.unpack_lsb ? reverse_bits(p[i]) : p[i];
	return 0;
}

static uint32 on_GetPolygonStipple(Context *c, int, const Arg *a)
{
	if (a[0].u == 0 || !readable(a[0].u, 128))
		return 0;
	for (int i = 0; i < 128; i++) {
		const uint8 b = c->a.k.polygon_stipple[i];
		WriteMacInt8(a[0].u + i, b);		// Whatever GL_PACK_LSB_FIRST is, as Apple's
	}
	return 0;
}

static uint32 on_LogicOp(Context *c, int, const Arg *a)
{
	c->a.k.logic_op = a[0].u;
	return 0;
}

static uint32 on_IndexMask(Context *c, int, const Arg *a)
{
	c->a.k.index_mask = a[0].u;
	return 0;
}

static uint32 on_ClearIndex(Context *c, int, const Arg *a)
{
	c->a.k.clear_index = (float)a[0].d;
	return 0;
}

static uint32 on_ClearAccum(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.k.accum_clear[i] = a[i].d < -1 ? -1 : a[i].d > 1 ? 1 : (float)a[i].d;
	return 0;
}

// The flag is kept as the byte given, as Apple's is: glGetIntegerv gives it back
static uint32 on_EdgeFlag(Context *c, int f, const Arg *a)
{
	if (f == F_glEdgeFlag)
		c->a.k.edge_flag = (uint8)a[0].u;
	else if (a[0].u && readable(a[0].u, 1))
		c->a.k.edge_flag = *host_addr(a[0].u);
	return 0;
}

static uint32 on_PixelTransfer(Context *c, int f, const Arg *a)
{
	Kept &k = c->a.k;
	const uint32 pname = a[0].u;
	const double d = f == F_glPixelTransferf ? a[1].d : (double)(int32)a[1].u;
	switch (pname) {
	case GL_MAP_COLOR: k.map_color = d != 0; break;
	case GL_MAP_STENCIL: k.map_stencil = d != 0; break;
	case GL_INDEX_SHIFT: k.index_shift = (int32)nearbyint(d); break;
	case GL_INDEX_OFFSET: k.index_offset = (int32)nearbyint(d); break;
	case GL_DEPTH_SCALE: k.depth_scale = (float)d; break;
	case GL_DEPTH_BIAS: k.depth_bias = (float)d; break;
	case GL_RED_SCALE: case GL_GREEN_SCALE: case GL_BLUE_SCALE: case GL_ALPHA_SCALE:
		k.scale[transfer_channel(pname)] = (float)d;
		break;
	default:
		k.bias[transfer_channel(pname)] = (float)d;
		break;
	}
	return 0;
}

// The maps from an index (GL_PIXEL_MAP_I_TO_I and GL_PIXEL_MAP_S_TO_S)
// hold integers, the others components from 0 to 1
static bool index_map(uint32 map)
{
	return map == GL_PIXEL_MAP_I_TO_I || map == GL_PIXEL_MAP_S_TO_S;
}

static uint32 on_PixelMap(Context *c, int f, const Arg *a)
{
	const uint32 map = a[0].u;
	const int32 n = (int32)a[1].u;
	const int size = f == F_glPixelMapusv ? 2 : 4;
	if (a[2].u == 0 || !readable(a[2].u, n * size))
		return 0;
	const uint8 *p = host_addr(a[2].u);
	std::vector<float> &m = c->pixel_map[map - GL_PIXEL_MAP_I_TO_I];
	m.resize(n);
	for (int i = 0; i < n; i++) {
		float v;
		if (f == F_glPixelMapfv) {
			v = bef(p + 4 * i);
			if (index_map(map))
				v = (float)(int32)v;
			else
				v = clamp01(v);
		} else if (index_map(map))
			v = f == F_glPixelMapusv ? (float)be16(p + 2 * i) : (float)(int32)be32(p + 4 * i);
		else
			v = f == F_glPixelMapusv ? be16(p + 2 * i) / 65535.0f : (float)(be32(p + 4 * i) / 4294967295.0);
		m[i] = v;
	}
	return 0;
}

static uint32 on_GetPixelMap(Context *c, int f, const Arg *a)
{
	const uint32 map = a[0].u;
	const std::vector<float> &m = c->pixel_map[map - GL_PIXEL_MAP_I_TO_I];
	const int size = f == F_glGetPixelMapusv ? 2 : 4;
	if (a[1].u == 0 || !readable(a[1].u, (uint32)m.size() * size))
		return 0;
	for (size_t i = 0; i < m.size(); i++) {
		const uint32 at = a[1].u + (uint32)i * size;
		const float v = m[i];
		if (f == F_glGetPixelMapfv)
			write_float(at, v);
		else if (index_map(map)) {
			if (size == 2)
				WriteMacInt16(at, (uint16)(int32)v);
			else
				WriteMacInt32(at, (uint32)(int32)v);
		} else if (size == 2)
			WriteMacInt16(at, (uint16)(v * 65535.0f));
		else {
			const float x = v * 4294967296.0f;
			WriteMacInt32(at, x >= 4294967296.0f ? 0xffffffff : (uint32)x);
		}
	}
	return 0;
}

static uint32 on_BlendColorEXT(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.k.blend_color[i] = clamp01((float)a[i].d);
	return 0;
}

static uint32 on_BlendEquationEXT(Context *c, int, const Arg *a)
{
	c->a.k.blend_equation = a[0].u;
	return 0;
}

static uint32 on_ArrayPointerKept(Context *c, int f, const Arg *a)
{
	if (f == F_glIndexPointer) {
		c->ca.index.type = a[0].u;
		c->ca.index.size = 1;
		c->ca.index.set_stride((int32)a[1].u);
		c->ca.index.ptr = a[2].u;
	} else {
		c->ca.edge_flag.stride = (int32)a[0].u ? (int32)a[0].u : 1;
		c->ca.edge_flag.ptr = a[1].u;
	}
	return 0;
}

// Textures all stay resident, and the priorities are kept for glGetTexParameter
static uint32 on_PrioritizeTextures(Context *c, int, const Arg *a)
{
	const int32 n = (int32)a[0].u;
	if (n <= 0 || !readable(a[1].u, 4 * n) || !readable(a[2].u, 4 * n))
		return 0;
	const uint8 *names = host_addr(a[1].u), *pri = host_addr(a[2].u);
	for (int i = 0; i < n; i++) {
		const uint32 name = be32(names + 4 * i);
		if (name == 0)
			continue;
		if (Texture *t = find_texture(c, name))
			t->priority = clamp01(bef(pri + 4 * i));
	}
	return 0;
}

// The calls Apple's OpenGL 1.2.4 exports and does nothing in: they return
// with no error whatever they are given (measured with the software
// renderer). These are the ones we do the same in.
static uint32 on_AppleStub(Context *, int, const Arg *)
{
	return 0;
}

const CallEntry attrib_calls[] = {
	{F_glPushAttrib, on_PushAttrib},
	{F_glPopAttrib, on_PopAttrib},
	{F_glPushClientAttrib, on_PushClientAttrib},
	{F_glPopClientAttrib, on_PopClientAttrib},
	{F_glHint, on_Hint},
	{F_glLineStipple, on_LineStipple},
	{F_glPolygonStipple, on_PolygonStipple},
	{F_glGetPolygonStipple, on_GetPolygonStipple},
	{F_glLogicOp, on_LogicOp},
	{F_glIndexMask, on_IndexMask},
	{F_glClearIndex, on_ClearIndex},
	{F_glClearAccum, on_ClearAccum},
	{F_glEdgeFlag, on_EdgeFlag},
	{F_glEdgeFlagv, on_EdgeFlag},
	{F_glPixelTransferf, on_PixelTransfer},
	{F_glPixelTransferi, on_PixelTransfer},
	{F_glPixelMapfv, on_PixelMap},
	{F_glPixelMapuiv, on_PixelMap},
	{F_glPixelMapusv, on_PixelMap},
	{F_glGetPixelMapfv, on_GetPixelMap},
	{F_glGetPixelMapuiv, on_GetPixelMap},
	{F_glGetPixelMapusv, on_GetPixelMap},
	{F_glBlendColorEXT, on_BlendColorEXT},
	{F_glBlendEquationEXT, on_BlendEquationEXT},
	{F_glIndexPointer, on_ArrayPointerKept},
	{F_glEdgeFlagPointer, on_ArrayPointerKept},
	{F_glPrioritizeTextures, on_PrioritizeTextures},

	// OpenGL 1.2's names of the blend calls: Apple's do nothing, only the EXT names work
	{F_glBlendColor, on_AppleStub},
	{F_glBlendEquation, on_AppleStub},
	// 3D and compressed textures
	{F_glTexImage3D, on_AppleStub},
	{F_glTexSubImage3D, on_AppleStub},
	{F_glCopyTexSubImage3D, on_AppleStub},
	{F_glCompressedTexImage1DARB, on_AppleStub},
	{F_glCompressedTexImage2DARB, on_AppleStub},
	{F_glCompressedTexImage3DARB, on_AppleStub},
	{F_glCompressedTexSubImage1DARB, on_AppleStub},
	{F_glCompressedTexSubImage2DARB, on_AppleStub},
	{F_glCompressedTexSubImage3DARB, on_AppleStub},
	{F_glGetCompressedTexImageARB, on_AppleStub},
	// The imaging subset
	{F_glColorTable, on_AppleStub},
	{F_glColorSubTable, on_AppleStub},
	{F_glColorTableParameterfv, on_AppleStub},
	{F_glColorTableParameteriv, on_AppleStub},
	{F_glCopyColorTable, on_AppleStub},
	{F_glCopyColorSubTable, on_AppleStub},
	{F_glGetColorTable, on_AppleStub},
	{F_glGetColorTableParameterfv, on_AppleStub},
	{F_glGetColorTableParameteriv, on_AppleStub},
	{F_glConvolutionFilter1D, on_AppleStub},
	{F_glConvolutionFilter2D, on_AppleStub},
	{F_glConvolutionParameterf, on_AppleStub},
	{F_glConvolutionParameterfv, on_AppleStub},
	{F_glConvolutionParameteri, on_AppleStub},
	{F_glConvolutionParameteriv, on_AppleStub},
	{F_glCopyConvolutionFilter1D, on_AppleStub},
	{F_glCopyConvolutionFilter2D, on_AppleStub},
	{F_glGetConvolutionFilter, on_AppleStub},
	{F_glGetConvolutionParameterfv, on_AppleStub},
	{F_glGetConvolutionParameteriv, on_AppleStub},
	{F_glSeparableFilter2D, on_AppleStub},
	{F_glGetSeparableFilter, on_AppleStub},
	{F_glHistogram, on_AppleStub},
	{F_glGetHistogram, on_AppleStub},
	{F_glGetHistogramParameterfv, on_AppleStub},
	{F_glGetHistogramParameteriv, on_AppleStub},
	{F_glResetHistogram, on_AppleStub},
	{F_glMinmax, on_AppleStub},
	{F_glGetMinmax, on_AppleStub},
	{F_glGetMinmaxParameterfv, on_AppleStub},
	{F_glGetMinmaxParameteriv, on_AppleStub},
	{F_glResetMinmax, on_AppleStub},
	// The secondary colour: Apple's takes it and has no state for it
	{F_glSecondaryColor3bEXT, on_AppleStub}, {F_glSecondaryColor3bvEXT, on_AppleStub},
	{F_glSecondaryColor3dEXT, on_AppleStub}, {F_glSecondaryColor3dvEXT, on_AppleStub},
	{F_glSecondaryColor3fEXT, on_AppleStub}, {F_glSecondaryColor3fvEXT, on_AppleStub},
	{F_glSecondaryColor3iEXT, on_AppleStub}, {F_glSecondaryColor3ivEXT, on_AppleStub},
	{F_glSecondaryColor3sEXT, on_AppleStub}, {F_glSecondaryColor3svEXT, on_AppleStub},
	{F_glSecondaryColor3ubEXT, on_AppleStub}, {F_glSecondaryColor3ubvEXT, on_AppleStub},
	{F_glSecondaryColor3uiEXT, on_AppleStub}, {F_glSecondaryColor3uivEXT, on_AppleStub},
	{F_glSecondaryColor3usEXT, on_AppleStub}, {F_glSecondaryColor3usvEXT, on_AppleStub},
	{F_glSecondaryColorPointerEXT, on_AppleStub},
	{-1, NULL}
};

}	// namespace gl
