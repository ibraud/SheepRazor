/*
 *  gl_feedback.cpp - Selection and feedback of the OpenGL state machine
 *
 *  Part of SheepRazor
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  glRenderMode's other two modes. Nothing is drawn in them: what would
 *  have been drawn is clipped here, on the CPU, and either noted as a hit
 *  (GL_SELECT) or written to the program's buffer (GL_FEEDBACK).
 *
 *  OpenGL 1.2.1, sections 5.2 and 5.3. A buffer too small is filled to its
 *  end, part of a record or of a primitive included, before glRenderMode
 *  returns -1. The colours are those clipping gives (2.13.8): clamped, and
 *  one for the whole primitive when glShadeModel says GL_FLAT; fog is not
 *  in them.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_primitive.h"

namespace gl {

namespace {

const float W_MIN = 1e-5f;

// A vertex with its back colour: the one its Vtx has, or under two-sided
// lighting its VtxBack's. Padded to a multiple of 16 bytes: at 100 bytes,
// selection and feedback took 6% longer on a Raspberry Pi 5 after other
// work had run, though not when run alone
struct FVtx : Vtx {
	float bcol[4];
	float pad[3];
};
static_assert(sizeof(FVtx) % 16 == 0, "FVtx is a multiple of 16 bytes");

// --- Clipping to the whole view volume ---

// Distance of a vertex inside each plane: w, then x, y and z each way, then
// the user clip planes
float dist(const Vtx &v, int plane, const Env &env)
{
	switch (plane) {
	case 0: return v.c[3] - W_MIN;
	case 1: return v.c[3] + v.c[0];
	case 2: return v.c[3] - v.c[0];
	case 3: return v.c[3] + v.c[1];
	case 4: return v.c[3] - v.c[1];
	case 5: return v.c[3] + v.c[2];
	case 6: return v.c[3] - v.c[2];
	}
	const float *p = env.user[plane - 7];
	return p[0] * v.c[0] + p[1] * v.c[1] + p[2] * v.c[2] + p[3] * v.c[3];
}

void mix(const FVtx &a, const FVtx &b, float t, FVtx &r)
{
	for (int i = 0; i < 4; i++) {
		r.c[i] = a.c[i] + t * (b.c[i] - a.c[i]);
		r.col[i] = a.col[i] + t * (b.col[i] - a.col[i]);
		r.bcol[i] = a.bcol[i] + t * (b.bcol[i] - a.bcol[i]);
	}
	for (int i = 0; i < 3; i++) {
		r.stq[i] = a.stq[i] + t * (b.stq[i] - a.stq[i]);
		r.st1[i] = a.st1[i] + t * (b.st1[i] - a.st1[i]);
	}
	r.ez = a.ez + t * (b.ez - a.ez);
	r.r = a.r + t * (b.r - a.r);
	r.edge = a.edge;
}

bool clip_point(const Vtx &v, const Env &env)
{
	for (int plane = 0; plane < 7 + env.nuser; plane++)
		if (dist(v, plane, env) < 0)
			return false;
	return true;
}

bool clip_line(FVtx &a, FVtx &b, const Env &env)
{
	for (int plane = 0; plane < 7 + env.nuser; plane++) {
		const float da = dist(a, plane, env), db = dist(b, plane, env);
		if (da < 0 && db < 0)
			return false;
		if (da < 0) {
			FVtx t;
			mix(a, b, da / (da - db), t);
			a = t;
		} else if (db < 0) {
			FVtx t;
			mix(b, a, db / (db - da), t);
			b = t;
		}
	}
	return true;
}

// Sutherland and Hodgman's, as gl_primitive.cpp's, over all the planes
bool clip_polygon(std::vector<FVtx> &src, const Env &env)
{
	std::vector<FVtx> dst;
	for (int plane = 0; plane < 7 + env.nuser && src.size() >= 3; plane++) {
		dst.clear();
		for (size_t i = 0; i < src.size(); i++) {
			const FVtx &p = src[i], &q = src[(i + 1) % src.size()];
			const float dp = dist(p, plane, env), dq = dist(q, plane, env);
			if (dp >= 0)
				dst.push_back(p);
			if ((dp >= 0) != (dq >= 0)) {
				FVtx t;
				mix(p, q, dp / (dp - dq), t);
				t.edge = dp >= 0 ? true : p.edge;
				dst.push_back(t);
			}
		}
		src.swap(dst);
	}
	return src.size() >= 3;
}

// --- What a primitive becomes ---

// A depth as selection gives it: the whole range of 32 bits, worked out in
// single precision
uint32 depth_value(float z)
{
	const float x = z * 4294967296.0f;
	return x >= 4294967296.0f ? 0xffffffff : x <= 0 ? 0 : (uint32)x;
}

void hit(Context *c, float z)
{
	Modes &m = c->rm;
	if (!m.hit || z < m.zmin)
		m.zmin = z;
	if (!m.hit || z > m.zmax)
		m.zmax = z;
	m.hit = true;
}

void put(Context *c, float x)
{
	Modes &m = c->rm;
	if ((int32)m.used >= m.feedback_size) {
		m.overflow = true;
		return;
	}
	if (m.feedback_addr && readable(m.feedback_addr + 4 * m.used, 4))
		write_float(m.feedback_addr + 4 * m.used, x);
	m.used++;
}

void put_vertex(Context *c, const WinV &w, const float *col, const float *tex)
{
	const uint32 type = c->rm.feedback_type;
	put(c, w.x);
	put(c, w.y);
	if (type != GL_2D)
		put(c, w.z);
	if (type == GL_4D_COLOR_TEXTURE)
		put(c, w.inv_w != 0 ? 1 / w.inv_w : 0);		// The clip coordinate w (5.3)
	if (type == GL_3D_COLOR || type == GL_3D_COLOR_TEXTURE || type == GL_4D_COLOR_TEXTURE)
		for (int i = 0; i < 4; i++)
			put(c, col[i] < 0 ? 0 : col[i] > 1 ? 1 : col[i]);
	if (type == GL_3D_COLOR_TEXTURE || type == GL_4D_COLOR_TEXTURE)
		for (int i = 0; i < 4; i++)
			put(c, tex[i]);
}

void put_vtx(Context *c, const FVtx &v, bool back)
{
	WinV w;
	to_window(c->a, v, w);
	const float tex[4] = {v.stq[0], v.stq[1], v.r, v.stq[2]};
	if (c->rm.mode == GL_SELECT)
		hit(c, w.z);
	else
		put_vertex(c, w, back ? v.bcol : v.col, tex);
}

void point(Context *c, const FVtx &v, const Env &env)
{
	if (!clip_point(v, env))
		return;
	if (c->rm.mode == GL_FEEDBACK)
		put(c, (float)GL_POINT_TOKEN);
	put_vtx(c, v, false);
}

// With glShadeModel(GL_FLAT) a primitive has the colours of one of its
// vertices, 'flat' (2.13.7): NULL when it is smooth
static void flat_color(FVtx &v, const FVtx *flat)
{
	if (flat) {
		memcpy(v.col, flat->col, sizeof(v.col));
		memcpy(v.bcol, flat->bcol, sizeof(v.bcol));
	}
}

void line(Context *c, const FVtx &a0, const FVtx &b0, const Env &env, const FVtx *flat, bool back = false)
{
	FVtx a = a0, b = b0;
	flat_color(a, flat);
	flat_color(b, flat);
	Modes &m = c->rm;
	if (!clip_line(a, b, env))
		return;
	if (m.mode == GL_FEEDBACK) {
		put(c, (float)(m.line_reset ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN));
		m.line_reset = false;
	}
	put_vtx(c, a, back);
	put_vtx(c, b, back);
}

void polygon(Context *c, const FVtx *const *in, int n, const Env &env, bool all_edges, const FVtx *flat)
{
	const Attribs &st = c->a;
	if (n < 3)
		return;
	std::vector<FVtx> v;
	for (int i = 0; i < n; i++) {
		v.push_back(*in[i]);
		flat_color(v.back(), flat);
	}
	if (!clip_polygon(v, env))
		return;
	const int m = (int)v.size();
	float area = 0;
	std::vector<WinV> win(m);
	for (int i = 0; i < m; i++)
		to_window(st, v[i], win[i]);
	for (int i = 0; i < m; i++) {
		const WinV &p = win[i], &q = win[(i + 1) % m];
		area += p.x * q.y - q.x * p.y;
	}
	const bool front = (area > 0) == (st.front_face == GL_CCW);
	if (st.cull) {
		const uint32 cm = st.cull_mode;
		if (cm == GL_FRONT_AND_BACK || (cm == GL_FRONT && front) || (cm == GL_BACK && !front))
			return;
	}
	if (c->rm.mode == GL_SELECT) {
		for (int i = 0; i < m; i++)
			hit(c, win[i].z);
		return;
	}
	const uint32 mode = st.polygon_mode[front ? 0 : 1];
	if (mode == GL_LINE) {
		c->rm.line_reset = true;
		for (int i = 0; i < m; i++)
			if (all_edges || v[i].edge)
				line(c, v[i], v[(i + 1) % m], env, NULL, !front);
		return;
	}
	if (mode == GL_POINT) {
		for (int i = 0; i < m; i++)
			if (all_edges || v[i].edge) {
				put(c, (float)GL_POINT_TOKEN);
				put_vtx(c, v[i], !front);
			}
		return;
	}
	put(c, (float)GL_POLYGON_TOKEN);
	put(c, (float)m);
	for (int i = 0; i < m; i++)
		put_vtx(c, v[i], !front);
}

// Ends the hit record being gathered, if there is one
void end_record(Context *c)
{
	Modes &m = c->rm;
	if (!m.hit)
		return;
	m.hit = false;
	std::vector<uint32> record;
	record.push_back((uint32)m.names.size());
	record.push_back(depth_value(m.zmin));
	record.push_back(depth_value(m.zmax));
	record.insert(record.end(), m.names.begin(), m.names.end());
	for (size_t i = 0; i < record.size(); i++) {
		if ((int32)m.used >= m.select_size) {
			m.overflow = true;
			return;
		}
		if (m.select_addr && readable(m.select_addr + 4 * m.used, 4))
			WriteMacInt32(m.select_addr + 4 * m.used, record[i]);
		m.used++;
	}
	m.hits++;
}

}	// namespace

// --- From the rest of the state machine ---

// What draw_prims was given, in selection or feedback mode
void feedback_prims(Context *c, uint32 mode, const Vtx *in, int n, bool cont, const VtxBack *back)
{
	Env env;
	env.nuser = 0;
	user_planes(c->a, c->stacks[1].back(), env);
	std::vector<FVtx> fv(n);
	for (int i = 0; i < n; i++) {
		static_cast<Vtx &>(fv[i]) = in[i];
		memcpy(fv[i].bcol, back ? back[i].col : in[i].col, sizeof(fv[i].bcol));
	}
	const FVtx *v = &fv[0];
	const FVtx *p[4];
	const bool flat = c->a.shade_model == GL_FLAT;
#define FLAT(k) (flat ? &v[k] : NULL)
	switch (mode) {
	case GL_POINTS:
		for (int i = 0; i < n; i++)
			point(c, v[i], env);
		break;
	case GL_LINES:
		for (int i = 0; i + 1 < n; i += 2) {
			c->rm.line_reset = true;
			line(c, v[i], v[i + 1], env, FLAT(i + 1));
		}
		break;
	case GL_LINE_STRIP:
	case GL_LINE_LOOP:
		if (!cont)
			c->rm.line_reset = true;
		for (int i = 0; i + 1 < n; i++)
			line(c, v[i], v[i + 1], env, FLAT(i + 1));
		if (mode == GL_LINE_LOOP && n > 2)
			line(c, v[n - 1], v[0], env, FLAT(0));
		break;
	case GL_TRIANGLES:
		for (int i = 0; i + 2 < n; i += 3) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2];
			polygon(c, p, 3, env, false, FLAT(i + 2));
		}
		break;
	case GL_TRIANGLE_STRIP:
		for (int i = 0; i + 2 < n; i++) {
			if (i & 1) {
				p[0] = &v[i + 1]; p[1] = &v[i];
			} else {
				p[0] = &v[i]; p[1] = &v[i + 1];
			}
			p[2] = &v[i + 2];
			polygon(c, p, 3, env, true, FLAT(i + 2));
		}
		break;
	case GL_TRIANGLE_FAN:
		for (int i = 1; i + 1 < n; i++) {
			p[0] = &v[0]; p[1] = &v[i]; p[2] = &v[i + 1];
			polygon(c, p, 3, env, true, FLAT(i + 1));
		}
		break;
	case GL_QUADS:
		for (int i = 0; i + 3 < n; i += 4) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2]; p[3] = &v[i + 3];
			polygon(c, p, 4, env, false, FLAT(i + 3));
		}
		break;
	case GL_QUAD_STRIP:
		for (int i = 0; i + 3 < n; i += 2) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 3]; p[3] = &v[i + 2];
			polygon(c, p, 4, env, true, FLAT(i + 3));
		}
		break;
	case GL_POLYGON: {
		std::vector<const FVtx *> pp(n);
		for (int i = 0; i < n; i++)
			pp[i] = &v[i];
		polygon(c, &pp[0], n, env, false, FLAT(0));
		break;
	}
	}
#undef FLAT
}

// glBitmap, glDrawPixels and glCopyPixels in selection or feedback mode:
// the raster position, if it is valid
void feedback_raster(Context *c, uint32 token)
{
	const Attribs &a = c->a;
	if (!a.raster_valid)
		return;
	if (c->rm.mode == GL_SELECT) {
		hit(c, a.raster_pos[2]);
		return;
	}
	WinV w;
	w.x = a.raster_pos[0];
	w.y = a.raster_pos[1];
	w.z = a.raster_pos[2];
	w.inv_w = a.raster_w != 0 ? 1 / a.raster_w : 0;
	put(c, (float)token);
	put_vertex(c, w, a.raster_color, a.raster_tex);
}

// glRasterPos in selection mode, with a valid position: a hit at its depth (5.2)
void select_raster_pos(Context *c, float z)
{
	if (c->rm.mode == GL_SELECT)
		hit(c, z);
}

// --- Calls ---

static uint32 on_RenderMode(Context *c, int, const Arg *a)
{
	Modes &m = c->rm;
	const uint32 mode = a[0].u;
	if (mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	// A mode that writes to a buffer needs one
	if ((mode == GL_SELECT && m.select_addr == 0) || (mode == GL_FEEDBACK && m.feedback_addr == 0)) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	int32 result = 0;
	if (m.mode == GL_SELECT) {
		end_record(c);
		result = m.overflow ? -1 : m.hits;
		m.names.clear();
	} else if (m.mode == GL_FEEDBACK)
		result = m.overflow ? -1 : (int32)m.used;
	m.mode = mode;
	m.used = 0;
	m.hits = 0;
	m.hit = false;
	m.overflow = false;
	return (uint32)result;
}

static uint32 on_SelectBuffer(Context *c, int, const Arg *a)
{
	if ((int32)a[0].u < 0)
		set_error(c, GL_INVALID_VALUE);
	else if (c->rm.mode == GL_SELECT)
		set_error(c, GL_INVALID_OPERATION);
	else {
		c->rm.select_size = (int32)a[0].u;
		c->rm.select_addr = a[1].u;
	}
	return 0;
}

static uint32 on_FeedbackBuffer(Context *c, int, const Arg *a)
{
	const uint32 type = a[1].u;
	if ((int32)a[0].u < 0)
		set_error(c, GL_INVALID_VALUE);
	else if (type != GL_2D && type != GL_3D && type != GL_3D_COLOR && type != GL_3D_COLOR_TEXTURE
			&& type != GL_4D_COLOR_TEXTURE)
		set_error(c, GL_INVALID_ENUM);
	else if (c->rm.mode == GL_FEEDBACK)
		set_error(c, GL_INVALID_OPERATION);
	else {
		c->rm.feedback_size = (int32)a[0].u;
		c->rm.feedback_type = type;
		c->rm.feedback_addr = a[2].u;
	}
	return 0;
}

// The name stack is there in selection mode only: elsewhere its calls do
// nothing and are no error
static uint32 on_Names(Context *c, int f, const Arg *a)
{
	Modes &m = c->rm;
	if (m.mode != GL_SELECT)
		return 0;
	switch (f) {
	case F_glInitNames:
		end_record(c);
		m.names.clear();
		break;
	case F_glPushName:
		if (m.names.size() >= NAME_DEPTH)
			set_error(c, GL_STACK_OVERFLOW);
		else {
			end_record(c);
			m.names.push_back(a[0].u);
		}
		break;
	case F_glPopName:
		if (m.names.empty())
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			end_record(c);
			m.names.pop_back();
		}
		break;
	case F_glLoadName:
		if (m.names.empty())
			set_error(c, GL_INVALID_OPERATION);
		else {
			end_record(c);
			m.names.back() = a[0].u;
		}
		break;
	}
	return 0;
}

static uint32 on_PassThrough(Context *c, int, const Arg *a)
{
	if (c->rm.mode == GL_FEEDBACK) {
		put(c, (float)GL_PASS_THROUGH_TOKEN);
		put(c, (float)a[0].d);
	}
	return 0;
}

const CallEntry feedback_calls[] = {
	{F_glRenderMode, on_RenderMode},
	{F_glSelectBuffer, on_SelectBuffer},
	{F_glFeedbackBuffer, on_FeedbackBuffer},
	{F_glInitNames, on_Names},
	{F_glPushName, on_Names},
	{F_glPopName, on_Names},
	{F_glLoadName, on_Names},
	{F_glPassThrough, on_PassThrough},
	{-1, NULL}
};

}	// namespace gl
