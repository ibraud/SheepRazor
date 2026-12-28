/*
 *  gl_modes.cpp - The calls that set how fragments are drawn: glEnable, tests, masks, fog, the viewport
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

// --- glFog ---

// One glFog value: the parameter's name, its float value, and the value as an
// enum (GL_FOG_MODE takes one)
static void set_fog(Context *c, uint32 pname, float v, uint32 e)
{
	Attribs &st = c->a;
	switch (pname) {
	case GL_FOG_MODE:
		if (e == GL_LINEAR || e == GL_EXP || e == GL_EXP2)
			st.fog_mode = e;
		else
			set_error(c, GL_INVALID_ENUM);
		break;
	case GL_FOG_DENSITY: st.fog_density = v; break;
	case GL_FOG_START: st.fog_start = v; break;
	case GL_FOG_END: st.fog_end = v; break;
	case GL_FOG_INDEX: st.k.fog_index = v; break;		// Kept: this is RGBA only
	default: set_error(c, GL_INVALID_ENUM); break;	// Including GL_FOG_COLOR, which takes glFogfv
	}
}

// --- glEnable ---

static void set_enabled(Context *c, uint32 cap, bool on)
{
	Attribs &a = c->a;
	if (cap == GL_TEXTURE_2D) {
		a.tu[c->active_unit].texture_2d = on;
		return;
	}
	if (cap == GL_TEXTURE_1D) {
		a.tu[c->active_unit].texture_1d = on;
		return;
	}
	if (cap == GL_TEXTURE_3D) {
		a.tu[c->active_unit].texture_3d = on;
		return;
	}
	if (on)
		a.enabled.insert(cap);
	else
		a.enabled.erase(cap);
	if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) {
		a.clip_on[cap - GL_CLIP_PLANE0] = on;
		return;
	}
	if (const uint32 bit = gl_imaging::capability_bit(cap)) {		// A stage of the imaging subset
		a.img.on = on ? a.img.on | bit : a.img.on & ~bit;
		return;
	}
	switch (cap) {
	case GL_DEPTH_TEST: a.depth_test = on; break;
	case GL_STENCIL_TEST: a.stencil_test = on; break;
	case GL_BLEND: a.blend = on; break;
	case GL_ALPHA_TEST: a.alpha_test = on; break;
	case GL_CULL_FACE: a.cull = on; break;
	case GL_SCISSOR_TEST: a.scissor_test = on; break;
	case GL_POLYGON_OFFSET_FILL: a.offset_fill = on; break;
	case GL_POLYGON_OFFSET_LINE: a.offset_line = on; break;
	case GL_POLYGON_OFFSET_POINT: a.offset_point = on; break;
	case GL_LIGHTING: a.lit.lighting = on; break;
	case GL_NORMALIZE: a.normalize = on; break;
	case GL_RESCALE_NORMAL_EXT: a.rescale_normal = on; break;
	case GL_COLOR_LOGIC_OP: a.logic_op_on = on; break;
	case GL_POINT_SMOOTH: a.point_smooth = on; break;
	case GL_LINE_SMOOTH: a.line_smooth = on; break;
	case GL_POLYGON_SMOOTH: a.polygon_smooth = on; break;
	case GL_COLOR_SUM_EXT: a.color_sum = on; break;
	case GL_COLOR_MATERIAL:
		a.lit.colour_material = on;
		light::track_colour(a.lit, a.color);
		break;
	case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
		a.tu[c->active_unit].texgen[cap - GL_TEXTURE_GEN_S].on = on;
		break;
	case GL_FOG: a.fog = on; break;
	case 0x0B42: a.polygon_stipple = on; break;		// GL_POLYGON_STIPPLE
	case 0x0B24: a.line_stipple = on; break;			// GL_LINE_STIPPLE
	default:
		if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + light::LIGHTS) {
			a.lit.light[cap - GL_LIGHT0].on = on;
			break;
		}
		if (!on)
			break;

		break;
	}
}

static uint32 on_Viewport(Context *c, int, const Arg *a)
{
	if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	for (int i = 0; i < 4; i++)
		c->a.viewport[i] = (int32)a[i].u;
	if (c->a.viewport[2] > 2048) c->a.viewport[2] = 2048;
	if (c->a.viewport[3] > 2048) c->a.viewport[3] = 2048;
	return 0;
}

static uint32 on_DepthRange(Context *c, int, const Arg *a)
{
	c->a.depth_near = a[0].d < 0 ? 0 : a[0].d > 1 ? 1 : a[0].d;
	c->a.depth_far = a[1].d < 0 ? 0 : a[1].d > 1 ? 1 : a[1].d;
	return 0;
}

static uint32 on_Scissor(Context *c, int, const Arg *a)
{
	if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	for (int i = 0; i < 4; i++)
		c->a.scissor_box[i] = (int32)a[i].u;
	return 0;
}

// glDrawBuffer and glReadBuffer. The front and back buffers are one
// picture here, which each of their names stands for; GL_AUX0 to GL_AUX3
// are pictures of their own (select_buffers); GL_NONE draws no colour.
// The right buffers (there is no stereo) and auxiliary ones past
// AUX_BUFFERS are GL_INVALID_OPERATION, and to read from,
// GL_FRONT_AND_BACK and GL_NONE are GL_INVALID_ENUM (4.3.2; gl_check.cpp
// says so before this is called); they leave the buffer as it was.
static uint32 on_DrawBuffer(Context *c, int f, const Arg *a)
{
	const uint32 b = a[0].u;
	const bool right = b == GL_FRONT_RIGHT || b == GL_BACK_RIGHT || b == GL_RIGHT;
	const bool aux = b >= GL_AUX0 && b < GL_AUX0 + 4;
	if ((b != 0 && !(b >= GL_FRONT_LEFT && b <= GL_FRONT_AND_BACK) && !aux)
			|| (f == F_glReadBuffer && (b == 0 || b == GL_FRONT_AND_BACK)))
		set_error(c, GL_INVALID_ENUM);
	else if (right || (aux && b >= GL_AUX0 + AUX_BUFFERS))
		set_error(c, GL_INVALID_OPERATION);
	else {
		(f == F_glReadBuffer ? c->a.read_buffer : c->a.draw_buffer) = b;
		select_buffers(c);
	}
	return 0;
}

static uint32 on_ClipPlane(Context *c, int, const Arg *a)
{
	const uint32 i = a[0].u - GL_CLIP_PLANE0;
	if (i >= 6) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!readable(a[1].u, 32))
		return 0;
	const uint8 *src = host_addr(a[1].u);
	double eq[4];
	for (int k = 0; k < 4; k++)
		eq[k] = bed(src + 8 * k);
	// The equation is transformed by the inverse of the modelview matrix
	// now: p' = p M^-1. A singular M leaves it as given.
	Matrix minv;
	const bool ok = invert(c->stacks[0].back(), minv);
	for (int j = 0; j < 4; j++) {
		double s = 0;
		for (int k = 0; k < 4; k++)
			s += eq[k] * (ok ? minv.m[j * 4 + k] : (j == k ? 1 : 0));
		c->a.clip_plane[i][j] = (float)s;
	}
	return 0;
}

static uint32 on_GetClipPlane(Context *c, int, const Arg *a)
{
	const uint32 i = a[0].u - GL_CLIP_PLANE0;
	if (i >= 6) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!readable(a[1].u, 32))
		return 0;
	for (int k = 0; k < 4; k++)
		write_double(a[1].u + 8 * k, c->a.clip_plane[i][k]);
	return 0;
}

static uint32 on_Enable(Context *c, int f, const Arg *a)
{
	set_enabled(c, a[0].u, f == F_glEnable);
	return 0;
}

static uint32 on_IsEnabled(Context *c, int, const Arg *a)
{
	return capability(c, a[0].u) ? GL_TRUE : GL_FALSE;
}

static uint32 on_DepthFunc(Context *c, int, const Arg *a)
{
	c->a.depth_func = a[0].u;
	return 0;
}

static uint32 on_DepthMask(Context *c, int, const Arg *a)
{
	c->a.depth_mask = (uint8)a[0].u;
	return 0;
}

static uint32 on_StencilFunc(Context *c, int, const Arg *a)
{
	const uint32 func = a[0].u;
	if (func < GL_NEVER || func > GL_ALWAYS) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const int32 ref = (int32)a[1].u;
	c->a.stencil_func = func;
	// Clamped to what the stencil bits hold: 0 without any
	const int32 top = c->stencil_ok || !c->target ? (c->format.stencil ? 255 : 0) : 0;
	c->a.stencil_ref = ref < 0 ? 0 : ref > top ? top : ref;
	c->a.stencil_value_mask = a[2].u;
	return 0;
}

static uint32 on_StencilOp(Context *c, int, const Arg *a)
{
	if (stencil_op(a[0].u) < 0 || stencil_op(a[1].u) < 0 || stencil_op(a[2].u) < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	c->a.stencil_fail = a[0].u;
	c->a.stencil_zfail = a[1].u;
	c->a.stencil_zpass = a[2].u;
	return 0;
}

static uint32 on_StencilMask(Context *c, int, const Arg *a)
{
	c->a.stencil_writemask = a[0].u;
	return 0;
}

// The factors were checked (check_BlendFunc)
static uint32 on_BlendFunc(Context *c, int, const Arg *a)
{
	c->a.blend_src = a[0].u;
	c->a.blend_dst = a[1].u;
	return 0;
}

// glBlendEquation and glBlendEquationEXT: the five of EXT_blend_minmax and
// EXT_blend_subtract, and EXT_blend_logic_op's GL_LOGIC_OP, with which
// blending is glLogicOp's operation (logic_on in gl_draw.cpp). Apple's
// 1.2.4 refused GL_LOGIC_OP with GL_INVALID_ENUM and did not name that
// extension.
static uint32 on_BlendEquation(Context *c, int, const Arg *a)
{
	const uint32 e = a[0].u;
	if (e == GL_FUNC_ADD_EXT || e == GL_MIN_EXT || e == GL_MAX_EXT || e == GL_FUNC_SUBTRACT_EXT
		|| e == GL_FUNC_REVERSE_SUBTRACT_EXT || e == GL_LOGIC_OP)
		c->a.blend_equation = e;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

static uint32 on_BlendColor(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.blend_color[i] = clamp01((float)a[i].d);
	return 0;
}

static uint32 on_LogicOp(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_CLEAR && a[0].u <= GL_SET)
		c->a.logic_op = a[0].u;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

// Where glHint's target is kept in Attribs::hint, or -1 for none: the five
// of OpenGL 1.1, GL_APPLE_transform_hint's and GL_EXT_clip_volume_hint's
static int hint_index(uint32 target)
{
	if (target >= GL_PERSPECTIVE_CORRECTION_HINT && target <= GL_FOG_HINT)
		return target - GL_PERSPECTIVE_CORRECTION_HINT;
	if (target == GL_TRANSFORM_HINT_APPLE)
		return 5;
	if (target == GL_CLIP_VOLUME_CLIPPING_HINT_EXT)
		return 6;
	if (target == GL_TEXTURE_COMPRESSION_HINT_ARB)	// Kept: gl_s3tc.h compresses one way
		return 7;
	return -1;
}

// Hints are kept and given back. Nothing is drawn another way for one:
// the vertices are always transformed in floating point and clipped.
static uint32 on_Hint(Context *c, int, const Arg *a)
{
	const int i = hint_index(a[0].u);
	if (i < 0 || a[1].u < GL_DONT_CARE || a[1].u > GL_NICEST)
		set_error(c, GL_INVALID_ENUM);
	else
		c->a.hint[i] = a[1].u;
	return 0;
}

static uint32 on_AlphaFunc(Context *c, int, const Arg *a)
{
	c->a.alpha_func = a[0].u;
	c->a.alpha_ref = (float)a[1].d;
	return 0;
}

static uint32 on_Fog(Context *c, int f, const Arg *a)
{
	set_fog(c, a[0].u, f == F_glFogf ? (float)a[1].d : (float)(int32)a[1].u,
		f == F_glFogf ? (uint32)gl_image::to_int32(a[1].d) : a[1].u);
	return 0;
}

static uint32 on_Fogv(Context *c, int f, const Arg *a)
{
	// Colours and the other values come through a pointer
	const uint32 pname = a[0].u;
	const bool colour = pname == GL_FOG_COLOR;
	const int n = colour ? 4 : 1;
	if (a[1].u == 0 || !readable(a[1].u, 4 * n))
		return 0;
	const uint8 *p = host_addr(a[1].u);
	const uint32 type = f == F_glFogfv ? GL_FLOAT : GL_INT;
	float v[4];
	for (int i = 0; i < n; i++)
		v[i] = read_value(p + 4 * i, type, colour);
	if (colour) {
		for (int i = 0; i < 4; i++)
			c->a.fog_color[i] = clamp01(v[i]);
	} else
		set_fog(c, pname, v[0], (uint32)gl_image::to_int32(v[0]));
	return 0;
}

static uint32 on_ColorMask(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.color_mask[i] = (uint8)a[i].u;
	return 0;
}

static uint32 on_CullFace(Context *c, int, const Arg *a)
{
	c->a.cull_mode = a[0].u;
	return 0;
}

static uint32 on_FrontFace(Context *c, int, const Arg *a)
{
	c->a.front_face = a[0].u;
	return 0;
}

static uint32 on_ShadeModel(Context *c, int, const Arg *a)
{
	c->a.shade_model = a[0].u;
	return 0;
}

static uint32 on_PolygonMode(Context *c, int, const Arg *a)
{
	if (a[0].u == GL_FRONT || a[0].u == GL_FRONT_AND_BACK)
		c->a.polygon_mode[0] = a[1].u;
	if (a[0].u == GL_BACK || a[0].u == GL_FRONT_AND_BACK)
		c->a.polygon_mode[1] = a[1].u;
	return 0;
}

static uint32 on_PolygonOffset(Context *c, int, const Arg *a)
{
	c->a.offset_factor = (float)a[0].d;
	c->a.offset_units = (float)a[1].d;
	return 0;
}

static uint32 on_LineWidth(Context *c, int, const Arg *a)
{
	if (!(a[0].d > 0))
		set_error(c, GL_INVALID_VALUE);
	else
		c->a.line_width = (float)a[0].d;
	return 0;
}

static uint32 on_PointSize(Context *c, int, const Arg *a)
{
	if (!(a[0].d > 0))
		set_error(c, GL_INVALID_VALUE);
	else
		c->a.point_size = (float)a[0].d;
	return 0;
}

static uint32 on_ClearColor(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.clear_color[i] = clamp01((float)a[i].d);
	return 0;
}

static uint32 on_ClearDepth(Context *c, int, const Arg *a)
{
	c->a.clear_depth = a[0].d < 0 ? 0 : a[0].d > 1 ? 1 : a[0].d;
	return 0;
}

static uint32 on_ClearStencil(Context *c, int, const Arg *a)
{
	c->a.clear_stencil = (int32)(a[0].u & 0xff);
	return 0;
}

const CallEntry modes_calls[] = {
	{F_glViewport, on_Viewport},
	{F_glDepthRange, on_DepthRange},
	{F_glScissor, on_Scissor},
	{F_glDrawBuffer, on_DrawBuffer},
	{F_glReadBuffer, on_DrawBuffer},
	{F_glClipPlane, on_ClipPlane},
	{F_glGetClipPlane, on_GetClipPlane},
	{F_glEnable, on_Enable},
	{F_glDisable, on_Enable},
	{F_glIsEnabled, on_IsEnabled},
	{F_glDepthFunc, on_DepthFunc},
	{F_glDepthMask, on_DepthMask},
	{F_glStencilFunc, on_StencilFunc},
	{F_glStencilOp, on_StencilOp},
	{F_glStencilMask, on_StencilMask},
	{F_glBlendFunc, on_BlendFunc},
	{F_glBlendEquationEXT, on_BlendEquation},
	{F_glBlendColorEXT, on_BlendColor},
	{F_glBlendEquation, on_BlendEquation},		// OpenGL 1.2's names for the two
	{F_glBlendColor, on_BlendColor},
	{F_glLogicOp, on_LogicOp},
	{F_glHint, on_Hint},
	{F_glAlphaFunc, on_AlphaFunc},
	{F_glFogf, on_Fog},
	{F_glFogi, on_Fog},
	{F_glFogfv, on_Fogv},
	{F_glFogiv, on_Fogv},
	{F_glColorMask, on_ColorMask},
	{F_glCullFace, on_CullFace},
	{F_glFrontFace, on_FrontFace},
	{F_glShadeModel, on_ShadeModel},
	{F_glPolygonMode, on_PolygonMode},
	{F_glPolygonOffset, on_PolygonOffset},
	{F_glLineWidth, on_LineWidth},
	{F_glPointSize, on_PointSize},
	{F_glClearColor, on_ClearColor},
	{F_glClearDepth, on_ClearDepth},
	{F_glClearStencil, on_ClearStencil},
	{-1, NULL}
};

}	// namespace gl
