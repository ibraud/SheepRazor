/*
 *  gl_primitive.cpp - From transformed vertices to the triangles the GPU draws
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
 *  What OpenGL does with vertices once they are in clip coordinates:
 *  clipping against the near and far planes, w and the user clip planes,
 *  the viewport, fog, culling, polygon mode and offset, and points and
 *  lines as the triangles the GPU draws. Nothing here calls the GPU or
 *  reads the guest's memory: tests/opengl/test_primitive.cpp runs it alone.
 */

#include "gl_primitive.h"

#include <cmath>
#include <cstring>

namespace gl {

// The fog factor OpenGL 1.1 gives a fragment at eye coordinate z, clamped to
// 0..1. z is taken as its absolute value, the distance from the eye along the
// view direction. Here it is evaluated per vertex.
float fog_factor(const Attribs &a, float ez)
{
	const float z = fabsf(ez);
	float f;
	if (a.fog_mode == GL_LINEAR) {
		const float d = a.fog_end - a.fog_start;
		// The spec does not say what start == end gives: 1 up to end, then 0
		f = d != 0 ? (a.fog_end - z) / d : (z <= a.fog_end ? 1.0f : 0.0f);
	} else if (a.fog_mode == GL_EXP2) {
		const float x = a.fog_density * z;
		f = expf(-x * x);
	} else
		f = expf(-a.fog_density * z);
	return f >= 0 ? clamp01(f) : 0;		// NaN gives 0
}


void to_window(const Attribs &st, const Vtx &v, WinV &w)
{
	const float inv_w = 1.0f / v.c[3];
	const int32 *vp = st.viewport;
	w.x = vp[0] + (v.c[0] * inv_w + 1) * vp[2] * 0.5f;
	w.y = vp[1] + (v.c[1] * inv_w + 1) * vp[3] * 0.5f;
	w.z = (float)(st.depth_near + (v.c[2] * inv_w + 1) * 0.5 * (st.depth_far - st.depth_near));
	w.inv_w = inv_w;
	w.s = v.stq[0];
	w.t = v.stq[1];
	w.q = v.stq[2];
	w.s1 = v.st1[0];
	w.t1 = v.st1[1];
	w.q1 = v.st1[2];
	w.rq = 0;
	w.fog = st.fog ? fog_factor(st, v.ez) : 1;
	w.r = v.r;
	w.r1 = v.r1;
	w.col = v.col;
	w.sec = v.sec;
}

// The enabled user clip planes for this drawing, in clip coordinates. A plane
// is kept in eye coordinates, as glClipPlane left it, and the eye coordinates
// of a vertex are its clip coordinates with the inverse projection applied.
// So the plane is p' times the inverse of the projection in effect now.
void user_planes(const Attribs &a, const Matrix &projection, Env &env)
{
	env.nuser = 0;
	Matrix pinv;
	bool have_inverse = false;
	for (int i = 0; i < 6; i++) {
		if (!a.clip_on[i])
			continue;
		if (!have_inverse) {
			// A singular projection maps everything onto a plane; there is no clipping then
			if (!invert(projection, pinv))
				return;
			have_inverse = true;
		}
		const float *p = a.clip_plane[i];
		float *q = env.user[env.nuser++];
		for (int j = 0; j < 4; j++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += p[k] * pinv.m[j * 4 + k];
			q[j] = s;
		}
	}
}

namespace {

const float W_MIN = 1e-5f;

// Distance of a vertex inside each clipping plane: 0 to 2 are w, near and
// far; from 3 on, the user clip planes of env, in order
inline float plane_dist(const Vtx &v, int plane, const Env &env)
{
	switch (plane) {
	case 0: return v.c[3] - W_MIN;		// w > 0
	case 1: return v.c[2] + v.c[3];		// z >= -w
	case 2: return v.c[3] - v.c[2];		// z <= w
	default: {
		const float *p = env.user[plane - 3];
		return p[0] * v.c[0] + p[1] * v.c[1] + p[2] * v.c[2] + p[3] * v.c[3];
	}
	}
}

inline bool needs_clip(const Vtx &v, const Env &env)
{
	if (v.c[3] < W_MIN || v.c[2] < -v.c[3] || v.c[2] > v.c[3])
		return true;
	for (int i = 0; i < env.nuser; i++)
		if (plane_dist(v, 3 + i, env) < 0)
			return true;
	return false;
}

void lerp(const Vtx &a, const Vtx &b, float t, Vtx &r)
{
	for (int i = 0; i < 4; i++) {
		r.c[i] = a.c[i] + t * (b.c[i] - a.c[i]);
		r.col[i] = a.col[i] + t * (b.col[i] - a.col[i]);
	}
	for (int i = 0; i < 3; i++) {
		r.stq[i] = a.stq[i] + t * (b.stq[i] - a.stq[i]);
		r.st1[i] = a.st1[i] + t * (b.st1[i] - a.st1[i]);
	}
	r.ez = a.ez + t * (b.ez - a.ez);
	r.r = a.r + t * (b.r - a.r);
	r.edge = a.edge;
	r.r1 = a.r1 + t * (b.r1 - a.r1);
	for (int i = 0; i < 3; i++)
		r.sec[i] = a.sec[i] + t * (b.sec[i] - a.sec[i]);
}

// The texture coordinates of a primitive's vertices, ready for emit. The GPU
// divides what it interpolates by w only, so q goes into the 1/w it is
// given: u = s/w, v = t/w and 1/w' = q/w interpolate to s/q and t/q at each
// pixel. Scaling all of a primitive's s, t and q alike changes nothing, so
// they are scaled to make the largest q 1. Where q is 1 throughout, as for
// most programs, nothing changes. Untextured, or where q is 0 or of both
// signs, s and t are divided by q at the vertices instead, as before.
//
// q/w would weigh the colours too, where OpenGL has 1/w. So each vertex
// also gets rq = 1/q, and the shaders multiply its colours by it and divide
// what they interpolate by rq interpolated: colours by 1/w again. Where the
// smallest q is 1e-30 of the largest or less, rq stays 0 and q/w weighs the
// colours. So it does on Direct3D until dxc has rebuilt its shaders, which
// do not read rq before (see gpu_sdl.cpp).
void projective(WinV *v, int n, const Env &env)
{
	bool ones = true;
	float qmax = 0;
	for (int i = 0; i < n; i++) {
		ones = ones && v[i].q == 1;
		if (fabsf(v[i].q) > fabsf(qmax))
			qmax = v[i].q;
	}
	if (ones)
		return;
	bool apart = env.textured && qmax != 0 && std::isfinite(qmax);
	for (int i = 0; i < n && apart; i++)
		apart = (v[i].q > 0) == (qmax > 0) && v[i].q != 0;
	if (apart) {
		const float k = 1 / qmax;
		bool rq = true;
		for (int i = 0; i < n; i++) {
			v[i].s *= k;
			v[i].t *= k;
			v[i].r *= k;
			v[i].rq = qmax / v[i].q;
			rq = rq && v[i].rq < 1e30f;		// Else the colours times rq could overflow
			v[i].q = v[i].q == qmax ? 1 : v[i].q * k;
		}
		for (int i = 0; i < n && !rq; i++)
			v[i].rq = 0;
		return;
	}
	for (int i = 0; i < n; i++) {
		if (v[i].q != 0) {
			v[i].s /= v[i].q;
			v[i].t /= v[i].q;
			v[i].r /= v[i].q;
		}
		v[i].q = 1;
	}
}

// What a vertex has for gpu::VertexMore: the third texture coordinates of a
// 3D texture, which go as s and t do, and the secondary colour of the
// colour sum. Fog takes its share of that as of the colour (OpenGL 1.2.1,
// 3.9 and 3.10: the sum comes before the fog).
void emit_more(Assembly &as, const WinV &w, const Env &env)
{
	gpu::VertexMore m;
	if (env.volume) {
		m.r = w.r * w.inv_w;
		m.r1 = w.r1 * w.inv_w;
	}
	if (env.sum) {
		const float *sec = as.flat_sec ? as.flat_sec : w.sec;
		const float f = env.fog ? w.fog : 1;
		m.sum_r = sec[0] * f;
		m.sum_g = sec[1] * f;
		m.sum_b = sec[2] * f;
		// The sum is clamped to 1 before the fog: after it, to what 1 becomes
		if (env.fog) {
			m.less_r = (1 - f) * (1 - env.fog_rgb[0]);
			m.less_g = (1 - f) * (1 - env.fog_rgb[1]);
			m.less_b = (1 - f) * (1 - env.fog_rgb[2]);
		}
	}
	as.more.push_back(m);
}

void emit(Assembly &as, const WinV &w, const float *col, const Env &env, float z_offset)
{
	if (env.more)
		emit_more(as, w, env);
	gpu::Vertex o;
	o.x = w.x;
	o.y = as.height - w.y;
	o.z = w.z + z_offset;
	o.inv_w = w.inv_w * w.q;
	o.r = col[0]; o.g = col[1]; o.b = col[2];
	o.a = env.alpha_one ? 1 : col[3];
	o.u = w.s * w.inv_w;
	o.v = w.t * w.inv_w;
	o.rq = w.rq;
	// Unit 1 is not folded by projective(): s/w, t/w and q/w are interpolated
	// without perspective, and the shader divides s by q
	o.u1 = w.s1 * w.inv_w;
	o.v1 = w.t1 * w.inv_w;
	o.g1 = w.q1 * w.inv_w;
	if (env.kd_color) {
		o.kr = col[0]; o.kg = col[1]; o.kb = col[2];
	} else
		o.kr = o.kg = o.kb = 1;
	if (env.ks_color) {
		o.sr = col[0]; o.sg = col[1]; o.sb = col[2];
	} else
		o.sr = o.sg = o.sb = 0;
	if (env.fog) {
		// Fog is the last step: f * colour + (1 - f) * fog colour. Where the
		// texture is drawn, the shader computes texture * kd + ks (with the
		// texture environment's decal mix before it), so kd and ks take the
		// factor and the fog colour; untextured, the colour itself does.
		const float f = w.fog, g = 1 - f;
		if (env.textured) {
			o.kr *= f; o.kg *= f; o.kb *= f;
			o.sr = o.sr * f + g * env.fog_rgb[0];
			o.sg = o.sg * f + g * env.fog_rgb[1];
			o.sb = o.sb * f + g * env.fog_rgb[2];
		} else {
			o.r = f * o.r + g * env.fog_rgb[0];
			o.g = f * o.g + g * env.fog_rgb[1];
			o.b = f * o.b + g * env.fog_rgb[2];
		}
	}
	as.out.push_back(o);
}

// The steepest slope of depth across a polygon, for glPolygonOffset
float depth_slope(const WinV *v, int n)
{
	for (int i = 1; i + 1 < n; i++) {
		const float ax = v[i].x - v[0].x, ay = v[i].y - v[0].y, az = v[i].z - v[0].z;
		const float bx = v[i + 1].x - v[0].x, by = v[i + 1].y - v[0].y, bz = v[i + 1].z - v[0].z;
		const float nz = ax * by - ay * bx;
		if (fabsf(nz) < 1e-6f)
			continue;
		const float dzdx = fabsf((ay * bz - az * by) / nz), dzdy = fabsf((az * bx - ax * bz) / nz);
		return dzdx > dzdy ? dzdx : dzdy;
	}
	return 0;
}

// The colour of a polygon's corner: its own, or where the polygon is flat,
// flat_col, the provoking vertex's. draw_polygon() has made both the back
// colours for a back face, where there are some (Assembly::back).
inline const float *corner_colour(const WinV &w, const float *flat_col)
{
	return flat_col ? flat_col : w.col;
}

// Points and lines, as OpenGL 1.2.1 has them (3.3, 3.4):
// - plain, they are whole pixels. The size or width is rounded to a whole
//   number, at least 1 and at most the greatest the library gives
//   (MAX_POINT_SIZE, MAX_LINE_WIDTH). A point is a square of that many
//   pixels, centred on the pixel it is in (odd sizes) or on the pixel
//   corner nearest to it (even ones). A line is that many pixels across in
//   the direction it runs least along, the line itself in their middle
//   (3.4.2: the line is moved back by half of the width less one, and each
//   of its pixels becomes a row of them from there on).
// - smooth (GL_POINT_SMOOTH, GL_LINE_SMOOTH), a point is a disc and a line
//   a rectangle of the size or width given, to the same greatest, and each
//   fragment's alpha is multiplied by the part of its pixel that the shape
//   covers. The GPU works that out (gpu::DrawCovered): the shape goes to it
//   as two triangles a pixel wider all round, each vertex with where it is
//   from the shape's edges or centre.

// A whole number of pixels for a size or width, to the greatest there is
inline int whole_pixels(float size, float most)
{
	const float n = floorf((size < most ? size : most) + 0.5f);
	return n < 1 ? 1 : (int)n;
}

// The size or width a smooth point or line is drawn at
inline float smooth_size(float size, float most)
{
	return size > most ? most : size > 0 ? size : 1;
}

void emit_quad(Assembly &as, const WinV *q, const float *const *cols, const Env &env)
{
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(as, q[order[i]], cols[order[i]], env, 0);
}

// As emit(), for a vertex of an antialiased shape: it goes to as.cov_out, with c
void emit_covered(Assembly &as, const WinV &w, const float *col, const Env &env, float z_offset, const gpu::Cover &c)
{
	emit(as, w, col, env, z_offset);
	as.cov_out.push_back(as.out.back());
	as.out.pop_back();
	as.cov.push_back(c);
	// Its VertexMore goes in its Cover
	if (env.more) {
		as.cov.back().more = as.more.back();
		as.more.pop_back();
	}
}

// The direction (x, y) in the window, y up, as gpu::Cover::m has it: an
// angle from 0 to 2 pi in the target's pixels, whose y runs down
inline float cover_angle(float x, float y)
{
	const float a = atan2f(-y, x);
	return a < 0 ? a + 6.2831853f : a;
}

// How far beyond a shape's edge its triangles reach: a pixel whose centre
// is further out than 0.71 has nothing of the shape in it
const float COVER_MARGIN = 1;

// The vertex a part t of the way from a to b, t below 0 or above 1 too
// (the colours apart: see part_colour)
void part_way(const WinV &a, const WinV &b, float t, WinV &r)
{
	r = a;
	const float *fa = &a.x, *fb = &b.x;
	float *fr = &r.x;
	for (size_t k = 0; k < offsetof(WinV, col) / sizeof(float); k++)
		fr[k] = fa[k] + (fb[k] - fa[k]) * t;
	// Past an end, 1/w may not be what any point of the line has: the end's own then
	r.fog = clamp01(r.fog);
	if (!(r.inv_w > 0)) {
		const WinV &end = t < 0.5f ? a : b;
		const float x = r.x, y = r.y, z = r.z;
		r = end;
		r.x = x; r.y = y; r.z = z;
	}
}

void part_colour(const float *col_a, const float *col_b, float t, float *col)
{
	for (int k = 0; k < 4; k++)
		col[k] = clamp01(col_a[k] + (col_b[k] - col_a[k]) * t);
}

// A smooth line: the rectangle 'width' wide round the line from a to b,
// its ends square across it (3.4.2). Nothing where the line has no length.
void smooth_segment(Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env, float width)
{
	const float dx = b.x - a.x, dy = b.y - a.y;
	const float len = sqrtf(dx * dx + dy * dy);
	if (!(len > 1e-6f))
		return;
	const float tx = dx / len, ty = dy / len, nx = -ty, ny = tx;
	const float hw = width * 0.5f, e = COVER_MARGIN;
	gpu::Cover c;
	// The two sides and the two ends: where each one's inside is
	c.m[0] = cover_angle(-nx, -ny);
	c.m[1] = cover_angle(nx, ny);
	c.m[2] = cover_angle(tx, ty);
	c.m[3] = cover_angle(-tx, -ty);
	// Along the line from a, and across it
	const float along[4] = {-e, -e, len + e, len + e}, across[4] = {-(hw + e), hw + e, hw + e, -(hw + e)};
	WinV q[4];
	float cols[4][4];
	gpu::Cover cs[4];
	for (int i = 0; i < 4; i++) {
		part_way(a, b, along[i] / len, q[i]);
		q[i].x = a.x + tx * along[i] + nx * across[i];
		q[i].y = a.y + ty * along[i] + ny * across[i];
		part_colour(col_a, col_b, along[i] / len, cols[i]);
		cs[i] = c;
		cs[i].d[0] = hw - across[i];
		cs[i].d[1] = hw + across[i];
		cs[i].d[2] = along[i];
		cs[i].d[3] = len - along[i];
	}
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit_covered(as, q[order[i]], cols[order[i]], env, 0, cs[order[i]]);
}

void draw_segment(const Attribs &st, Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env)
{
	if (st.line_smooth) {
		smooth_segment(as, a, b, col_a, col_b, env, smooth_size(st.line_width, MAX_LINE_WIDTH));
		return;
	}
	const int n = whole_pixels(st.line_width, MAX_LINE_WIDTH);
	const bool x_major = fabsf(b.x - a.x) >= fabsf(b.y - a.y);
	// Half the width either side of the line. The 64th keeps a line along a
	// pixel boundary in the pixel above.
	const float lo = -0.5f * n + 1.0f / 64, hi = lo + n;
	const float ox = x_major ? 0 : 1, oy = x_major ? 1 : 0;
	WinV q[4] = {a, a, b, b};
	q[0].x += ox * lo; q[0].y += oy * lo;
	q[1].x += ox * hi; q[1].y += oy * hi;
	q[2].x += ox * hi; q[2].y += oy * hi;
	q[3].x += ox * lo; q[3].y += oy * lo;
	const float *cols[4] = {col_a, col_a, col_b, col_b};
	emit_quad(as, q, cols, env);
}

// A smooth point: the disc of the point's size round it (3.3)
void smooth_point(const Attribs &st, Assembly &as, const WinV &p, const float *col, const Env &env)
{
	const float r = smooth_size(st.point_size, MAX_POINT_SIZE) * 0.5f, h = r + COVER_MARGIN;
	static const float sx[4] = {-1, 1, 1, -1}, sy[4] = {-1, -1, 1, 1};
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++) {
		const int k = order[i];
		WinV q = p;
		q.x += sx[k] * h;
		q.y += sy[k] * h;
		gpu::Cover c;
		c.m[0] = gpu::COVER_DISC;
		c.d[0] = sx[k] * h;
		c.d[1] = -sy[k] * h;			// The target's y runs down
		c.d[2] = r;
		emit_covered(as, q, col, env, 0, c);
	}
}

void draw_point_win(const Attribs &st, Assembly &as, const WinV &p, const float *col, const Env &env)
{
	if (st.point_smooth) {
		smooth_point(st, as, p, col, env);
		return;
	}
	const int n = whole_pixels(st.point_size, MAX_POINT_SIZE);
	const float x0 = (n & 1) ? floorf(p.x) - (n - 1) / 2 : floorf(p.x + 0.5f) - n / 2;
	const float y0 = (n & 1) ? floorf(p.y) - (n - 1) / 2 : floorf(p.y + 0.5f) - n / 2;
	WinV q[4] = {p, p, p, p};
	q[0].x = x0; q[0].y = y0;
	q[1].x = x0 + n; q[1].y = y0;
	q[2].x = x0 + n; q[2].y = y0 + n;
	q[3].x = x0; q[3].y = y0 + n;
	const float *cols[4] = {col, col, col, col};
	emit_quad(as, q, cols, env);
}

// A stippled line: the parts of it whose bits of glLineStipple's pattern
// are set. A bit is for 'repeat' steps along the line, and as.stipple
// counts the steps so far: on across the lines of a strip. A step is a
// pixel along the line's longer side or, for a smooth line, a unit of its
// length: each is one of the squares the line's rectangle is cut into
// (3.4.2).
void draw_stippled(const Attribs &st, Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b,
	const Env &env)
{
	const float dx = fabsf(b.x - a.x), dy = fabsf(b.y - a.y);
	const int n = (int)((st.line_smooth ? sqrtf(dx * dx + dy * dy) : dx > dy ? dx : dy) + 0.5f);
	const int repeat = st.line_repeat > 0 ? st.line_repeat : 1;
	int start = -1;
	for (int i = 0; i <= n; i++) {
		const bool on = i < n && ((st.line_pattern >> (((as.stipple + i) / repeat) & 15)) & 1);
		if (on && start < 0)
			start = i;
		if (on || start < 0)
			continue;
		// Steps start to i - 1: the ends are a part of the way along, and so are their colours
		const float t0 = (float)start / n, t1 = (float)i / n;
		WinV p0, p1;
		part_way(a, b, t0, p0);
		part_way(a, b, t1, p1);
		float c0[4], c1[4];
		part_colour(col_a, col_b, t0, c0);
		part_colour(col_a, col_b, t1, c1);
		draw_segment(st, as, p0, p1, c0, c1, env);
		start = -1;
	}
	as.stipple += n;
}

// A line between two window vertices, stippled or not as the state says
inline void draw_win_line(const Attribs &st, Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b,
	const Env &env)
{
	if (st.line_stipple)
		draw_stippled(st, as, a, b, col_a, col_b, env);
	else
		draw_segment(st, as, a, b, col_a, col_b, env);
}

// --- Antialiased polygons (GL_POLYGON_SMOOTH; OpenGL 1.2.1, 3.5.1) ---

// The vertex at (x, y) of the plane through a triangle's three, inside it or
// not: what the GPU would interpolate there. The colours and what else it
// weighs by 1/w are found the same way. Where 1/w would not be above 0,
// the vertex is 'nearest' moved there.
gpu::Vertex on_plane(const gpu::Vertex *t, float den, float x, float y, int nearest)
{
	const float l1 = ((x - t[0].x) * (t[2].y - t[0].y) - (t[2].x - t[0].x) * (y - t[0].y)) / den;
	const float l2 = ((t[1].x - t[0].x) * (y - t[0].y) - (x - t[0].x) * (t[1].y - t[0].y)) / den;
	const float l[3] = {1 - l1 - l2, l1, l2};
	gpu::Vertex r = t[nearest];
	r.x = x;
	r.y = y;
	const float iw = l[0] * t[0].inv_w + l[1] * t[1].inv_w + l[2] * t[2].inv_w;
	const float least = 1e-3f * t[nearest].inv_w;
	if (!(iw > least))
		return r;
	r.inv_w = iw;
#define FLAT(m) r.m = l[0] * t[0].m + l[1] * t[1].m + l[2] * t[2].m
#define DEEP(m) r.m = (l[0] * t[0].m * t[0].inv_w + l[1] * t[1].m * t[1].inv_w + l[2] * t[2].m * t[2].inv_w) / iw
	FLAT(z); FLAT(u); FLAT(v); FLAT(u1); FLAT(v1); FLAT(g1);
	DEEP(r); DEEP(g); DEEP(b); DEEP(a); DEEP(kr); DEEP(kg); DEEP(kb); DEEP(sr); DEEP(sg); DEEP(sb); DEEP(rq);
#undef FLAT
#undef DEEP
	r.z = clamp01(r.z);
	r.r = clamp01(r.r); r.g = clamp01(r.g); r.b = clamp01(r.b); r.a = clamp01(r.a);
	return r;
}

// An edge of a polygon in the target's pixels: n . p - c is how far p is inside it
struct PolyEdge {
	float nx, ny, c;
	float angle;				// Of (nx, ny): Cover::m
	bool ok;					// False for an edge with no length
};

// A polygon of m corners drawn by coverage: each fragment's alpha times the
// part of its pixel inside the polygon. A triangle is one triangle, moved
// out by a pixel along its edges so that every pixel it touches gets a
// fragment, and its fragments are tried against its three edges. A polygon
// of more corners is a fan round its middle, each triangle moved out along
// the one edge of the polygon it has; between two of the fan's triangles a
// pixel still goes to one of them. A triangle's fragments are tried against
// its edge, the edges before and after it, and the edge across the polygon
// from it: all of a quad's. A polygon of more corners than four is right
// but where it is so small or thin that a pixel has another of its edges in it.
// Kept out of draw_polygon(), which every plain polygon goes through: inlined there it made each one slower
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void smooth_polygon(Assembly &as, const WinV *win, int m, const float *flat_col, const Env &env, float z_offset)
{
	// The corners as the GPU would get them
	const size_t at = as.out.size();
	for (int i = 0; i < m; i++)
		emit(as, win[i], corner_colour(win[i], flat_col), env, z_offset);
	std::vector<gpu::Vertex> v(as.out.begin() + at, as.out.end());
	as.out.resize(at);
	// Not done yet: the corners' VertexMore (a 3D texture's third coordinate
	// and the secondary colour) is dropped, so an antialiased polygon has neither
	if (env.more)
		as.more.resize(as.more.size() - m);

	float area = 0;
	for (int i = 0; i < m; i++)
		area += v[i].x * v[(i + 1) % m].y - v[(i + 1) % m].x * v[i].y;
	if (area == 0)
		return;
	const float turn = area > 0 ? 1.0f : -1.0f;
	std::vector<PolyEdge> edge(m);
	for (int i = 0; i < m; i++) {
		const gpu::Vertex &p = v[i], &q = v[(i + 1) % m];
		const float ex = q.x - p.x, ey = q.y - p.y, len = sqrtf(ex * ex + ey * ey);
		PolyEdge &e = edge[i];
		e.ok = len > 1e-6f;
		if (!e.ok)
			continue;
		e.nx = -ey / len * turn;
		e.ny = ex / len * turn;
		e.c = e.nx * p.x + e.ny * p.y;
		e.angle = atan2f(e.ny, e.nx);		// In the target's pixels already
		if (e.angle < 0)
			e.angle += 6.2831853f;
	}

	// The middle of a polygon of more corners than three: the mean of its
	// corners, as the GPU would interpolate it (see on_plane)
	gpu::Vertex mid = v[0];
	if (m > 3) {
		float *f = &mid.x;
		const int fields = sizeof(gpu::Vertex) / sizeof(float);
		for (int k = 0; k < fields; k++)
			f[k] = 0;
		// Positions, 1/w and what is not weighed by it as they are; the rest weighed by 1/w
		static const bool deep[20] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0};
		static_assert(sizeof(gpu::Vertex) == 20 * sizeof(float), "a Vertex is twenty numbers");
		for (int i = 0; i < m; i++) {
			const float *g = &v[i].x;
			for (int k = 0; k < fields; k++)
				f[k] += (deep[k] ? g[k] * v[i].inv_w : g[k]) / m;
		}
		for (int k = 0; k < fields; k++)
			if (deep[k])
				f[k] = mid.inv_w > 0 ? f[k] / mid.inv_w : (&v[0].x)[k];
	}

	const int tris = m > 3 ? m : 1;
	for (int i = 0; i < tris; i++) {
		gpu::Vertex tri[3] = {v[0], v[1], v[2]};
		// The triangle's sides: the polygon's edge a side is on, or -1 for a side inside the polygon
		int side[3] = {0, 1, 2};
		int slot[4] = {0, 1, 2, -1};
		if (m > 3) {
			tri[0] = mid; tri[1] = v[i]; tri[2] = v[(i + 1) % m];
			side[0] = side[2] = -1;
			side[1] = i;
			slot[0] = i; slot[1] = (i + m - 1) % m; slot[2] = (i + 1) % m; slot[3] = (i + m / 2) % m;
			if (slot[3] == slot[1] || slot[3] == slot[2])
				slot[3] = -1;
		}
		const float den = (tri[1].x - tri[0].x) * (tri[2].y - tri[0].y) - (tri[2].x - tri[0].x) * (tri[1].y - tri[0].y);
		if (fabsf(den) < 1e-6f)
			continue;
		// Each side's line: a polygon's edge moved out by the margin, or a side as it is
		float sn[3][2], sc[3];
		for (int k = 0; k < 3; k++) {
			const gpu::Vertex &p = tri[k], &q = tri[(k + 1) % 3];
			if (side[k] >= 0 && edge[side[k]].ok) {
				sn[k][0] = edge[side[k]].nx; sn[k][1] = edge[side[k]].ny;
				sc[k] = edge[side[k]].c - COVER_MARGIN;
			} else {
				const float ex = q.x - p.x, ey = q.y - p.y, len = sqrtf(ex * ex + ey * ey);
				const float way = den > 0 ? 1.0f : -1.0f;
				sn[k][0] = len > 0 ? -ey / len * way : 0;
				sn[k][1] = len > 0 ? ex / len * way : 0;
				sc[k] = sn[k][0] * p.x + sn[k][1] * p.y;
			}
		}
		gpu::Cover c;
		for (int k = 0; k < 4; k++)
			c.m[k] = slot[k] >= 0 && edge[slot[k]].ok ? edge[slot[k]].angle : gpu::COVER_NO_EDGE;
		// Its corners, where the sides' lines meet
		for (int k = 0; k < 3; k++) {
			const int j = (k + 2) % 3;			// The side before corner k
			const float det = sn[j][0] * sn[k][1] - sn[j][1] * sn[k][0];
			float x = tri[k].x, y = tri[k].y;
			if (fabsf(det) > 1e-6f) {
				x = (sc[j] * sn[k][1] - sc[k] * sn[j][1]) / det;
				y = (sn[j][0] * sc[k] - sn[k][0] * sc[j]) / det;
			}
			as.cov_out.push_back(on_plane(tri, den, x, y, k));
			for (int e = 0; e < 4; e++)
				c.d[e] = slot[e] >= 0 && edge[slot[e]].ok ? edge[slot[e]].nx * x + edge[slot[e]].ny * y - edge[slot[e]].c : 0;
			as.cov.push_back(c);
		}
	}
}

// A line in clip coordinates
void draw_line(const Attribs &st, Assembly &as, const Vtx &a0, const Vtx &b0, const float *flat, const Env &env)
{
	Vtx a = a0, b = b0;
	for (int plane = 0; plane < 3 + env.nuser; plane++) {
		const float da = plane_dist(a, plane, env), db = plane_dist(b, plane, env);
		if (da < 0 && db < 0)
			return;
		if (da < 0) {
			Vtx t;
			lerp(a, b, da / (da - db), t);
			a = t;
		} else if (db < 0) {
			Vtx t;
			lerp(b, a, db / (db - da), t);
			b = t;
		}
	}
	WinV wv[2];
	to_window(st, a, wv[0]);
	to_window(st, b, wv[1]);
	projective(wv, 2, env);
	draw_win_line(st, as, wv[0], wv[1], flat ? flat : a.col, flat ? flat : b.col, env);
}

void draw_point(const Attribs &st, Assembly &as, const Vtx &v, const Env &env)
{
	if (needs_clip(v, env))
		return;
	WinV w;
	to_window(st, v, w);
	projective(&w, 1, env);
	draw_point_win(st, as, w, v.col, env);
}

// Clips a polygon against w, near, far and the user planes, into as.clip_a.
// False if nothing of it is left.
bool clip_polygon(Assembly &as, const Vtx *const *in, int n, const Env &env)
{
	std::vector<Vtx> &src = as.clip_a, &dst = as.clip_b;
	src.clear();
	for (int i = 0; i < n; i++)
		src.push_back(*in[i]);
	for (int plane = 0; plane < 3 + env.nuser && src.size() >= 3; plane++) {
		dst.clear();
		for (size_t i = 0; i < src.size(); i++) {
			const Vtx &p = src[i], &q = src[(i + 1) % src.size()];
			const float dp = plane_dist(p, plane, env), dq = plane_dist(q, plane, env);
			if (dp >= 0)
				dst.push_back(p);
			if ((dp >= 0) != (dq >= 0)) {
				// Where the polygon leaves the volume, the edge that follows
				// runs along the plane and is a boundary
				Vtx t;
				lerp(p, q, dp / (dp - dq), t);
				t.edge = dp >= 0 ? true : p.edge;
				dst.push_back(t);
			}
		}
		src.swap(dst);
	}
	return src.size() >= 3;
}

// Which way a polygon faces, from its area in window coordinates
bool faces_front(const Attribs &st, const WinV *win, int m)
{
	float area = 0;
	for (int i = 0; i < m; i++) {
		const WinV &p = win[i], &q = win[(i + 1) % m];
		area += p.x * q.y - q.x * p.y;
	}
	return (area > 0) == (st.front_face == GL_CCW);
}

// What glPolygonOffset adds to the depth of a polygon drawn in this mode
float polygon_offset(const Attribs &st, uint32 mode, const WinV *win, int m)
{
	const bool offset = mode == GL_FILL ? st.offset_fill : mode == GL_LINE ? st.offset_line : st.offset_point;
	if (!offset || (st.offset_factor == 0 && st.offset_units == 0))
		return 0;
	return st.offset_factor * depth_slope(win, m) + st.offset_units * (1.0f / (1 << 23));
}

// A back face's colours, where its vertices have back ones (two-sided
// lighting): each corner's colour and secondary colour in win[] are made
// those, and flat_col and as.flat_sec the provoking vertex's. A clipped
// polygon is clipped again with the back colours in place of the front
// ones; its corners come out where they did, as the clipping looks at the
// positions only. Kept out of draw_polygon(), as smooth_polygon() is.
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void back_colours(Assembly &as, const Vtx *const *in, int n, const Vtx *flat, bool clip, int m, const Env &env,
	const float *&flat_col)
{
	std::vector<WinV> &win = as.win;
	if (flat) {
		const VtxBack &b = as.back[flat - as.base];
		flat_col = b.col;
		as.flat_sec = b.sec;
	}
	if (!clip) {
		for (int i = 0; i < n; i++) {
			const VtxBack &b = as.back[in[i] - as.base];
			win[i].col = b.col;
			win[i].sec = b.sec;
		}
		return;
	}
	as.back_in.resize(n);
	as.back_ptr.resize(n);
	for (int i = 0; i < n; i++) {
		const VtxBack &b = as.back[in[i] - as.base];
		Vtx &v = as.back_in[i];
		v = *in[i];
		memcpy(v.col, b.col, sizeof(v.col));
		memcpy(v.sec, b.sec, sizeof(v.sec));
		as.back_ptr[i] = &v;
	}
	if (!clip_polygon(as, &as.back_ptr[0], n, env) || as.clip_a.size() != (size_t)m)
		return;			// Not expected: the same positions give the same corners
	for (int i = 0; i < m; i++) {
		win[i].col = as.clip_a[i].col;
		win[i].sec = as.clip_a[i].sec;
	}
}

// A polygon in clip coordinates; flat is the provoking vertex where it is
// all of one colour, or NULL. all_edges: every edge is a boundary, as in
// strips and fans, whatever glEdgeFlag said
void draw_polygon(const Attribs &st, Assembly &as, const Vtx *const *in, int n, const Vtx *flat, const Env &env,
	bool all_edges = false)
{
	if (n < 3)
		return;
	bool clip = false;
	for (int i = 0; i < n; i++)
		if (needs_clip(*in[i], env)) {
			clip = true;
			break;
		}

	// as.win only grows: to_window() sets every member of the m it is given,
	// so nothing of it is cleared for each polygon
	std::vector<WinV> &win = as.win;
	int m = n;
	if (clip) {
		if (!clip_polygon(as, in, n, env))
			return;
		// The colours point into clip_a, which stays put until the next polygon
		const std::vector<Vtx> &src = as.clip_a;
		m = (int)src.size();
		if (win.size() < (size_t)m)
			win.resize(m);
		for (int i = 0; i < m; i++)
			to_window(st, src[i], win[i]);
	} else {
		if (win.size() < (size_t)n)
			win.resize(n);
		for (int i = 0; i < n; i++)
			to_window(st, *in[i], win[i]);
	}
	projective(&win[0], m, env);

	const bool front = faces_front(st, &win[0], m);
	if (st.cull) {
		const uint32 cm = st.cull_mode;
		if (cm == GL_FRONT_AND_BACK || (cm == GL_FRONT && front) || (cm == GL_BACK && !front))
			return;
	}

	// The secondary colour goes as the colour does: the provoking vertex's
	// when flat, the back one's for a back face
	const float *flat_col = flat ? flat->col : NULL;
	as.flat_sec = flat ? flat->sec : NULL;
	if (!front && as.back)
		back_colours(as, in, n, flat, clip, m, env, flat_col);
	const uint32 mode = st.polygon_mode[front ? 0 : 1];
	const float z_offset = polygon_offset(st, mode, &win[0], m);
	if (mode == GL_LINE) {
		as.stipple = 0;				// The pattern starts again at each polygon, and runs on round its edges
		for (int i = 0; i < m; i++) {
			if (!all_edges && !(clip ? as.clip_a[i].edge : in[i]->edge))
				continue;
			WinV a = win[i], b = win[(i + 1) % m];
			a.z += z_offset;
			b.z += z_offset;
			draw_win_line(st, as, a, b, corner_colour(a, flat_col), corner_colour(b, flat_col), env);
		}
		return;
	}
	if (mode == GL_POINT) {
		for (int i = 0; i < m; i++) {
			if (!all_edges && !(clip ? as.clip_a[i].edge : in[i]->edge))
				continue;
			WinV p = win[i];
			p.z += z_offset;
			draw_point_win(st, as, p, corner_colour(p, flat_col), env);
		}
		return;
	}
	if (st.polygon_smooth) {
		smooth_polygon(as, &win[0], m, flat_col, env, z_offset);
		return;
	}
	for (int i = 1; i + 1 < m; i++) {
		emit(as, win[0], corner_colour(win[0], flat_col), env, z_offset);
		emit(as, win[i], corner_colour(win[i], flat_col), env, z_offset);
		emit(as, win[i + 1], corner_colour(win[i + 1], flat_col), env, z_offset);
	}
}

}	// namespace

// The triangles of n vertices put together as glBegin's mode says, added to
// as.out in the target's pixels (as.height of them, y down)
void assemble(const Attribs &st, const Env &env, uint32 mode, const Vtx *v, int n, Assembly &as, bool cont,
	const VtxBack *back)
{
	const bool flat = st.shade_model == GL_FLAT;
	const Vtx *p[4];
	// Whose secondary colour emit_more() takes: draw_polygon says for polygons, the lines here
	as.flat_sec = NULL;
	as.base = v;
	as.back = back;
	switch (mode) {
	case GL_POINTS:
		for (int i = 0; i < n; i++)
			draw_point(st, as, v[i], env);
		break;
	case GL_LINES:
		for (int i = 0; i + 1 < n; i += 2) {
			as.stipple = 0;				// The pattern starts again at each line
			as.flat_sec = flat ? v[i + 1].sec : NULL;
			draw_line(st, as, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		}
		break;
	case GL_LINE_STRIP:
	case GL_LINE_LOOP:
		if (!cont)					// Else the strip goes on, and its pattern with it
			as.stipple = 0;
		for (int i = 0; i + 1 < n; i++) {
			as.flat_sec = flat ? v[i + 1].sec : NULL;
			draw_line(st, as, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		}
		if (mode == GL_LINE_LOOP && n > 2) {
			as.flat_sec = flat ? v[0].sec : NULL;
			draw_line(st, as, v[n - 1], v[0], flat ? v[0].col : NULL, env);
		}
		break;
	case GL_TRIANGLES:
		for (int i = 0; i + 2 < n; i += 3) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2];
			draw_polygon(st, as, p, 3, flat ? &v[i + 2] : NULL, env);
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
			draw_polygon(st, as, p, 3, flat ? &v[i + 2] : NULL, env, true);
		}
		break;
	case GL_TRIANGLE_FAN:
		for (int i = 1; i + 1 < n; i++) {
			p[0] = &v[0]; p[1] = &v[i]; p[2] = &v[i + 1];
			draw_polygon(st, as, p, 3, flat ? &v[i + 1] : NULL, env, true);
		}
		break;
	case GL_QUADS:
		for (int i = 0; i + 3 < n; i += 4) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2]; p[3] = &v[i + 3];
			draw_polygon(st, as, p, 4, flat ? &v[i + 3] : NULL, env);
		}
		break;
	case GL_QUAD_STRIP:
		for (int i = 0; i + 3 < n; i += 2) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 3]; p[3] = &v[i + 2];
			draw_polygon(st, as, p, 4, flat ? &v[i + 3] : NULL, env, true);
		}
		break;
	case GL_POLYGON: {
		std::vector<const Vtx *> pp(n);
		for (int i = 0; i < n; i++)
			pp[i] = &v[i];
		draw_polygon(st, as, &pp[0], n, flat ? &v[0] : NULL, env);
		break;
	}
	}
}

// For gl_raster.cpp, whose pixel rectangles are no primitives
void emit_vertex(Assembly &as, const WinV &w, const float *col, const Env &env)
{
	emit(as, w, col, env, 0);
}

void emit_vertex_more(Assembly &as, const WinV &w, const Env &env)
{
	emit_more(as, w, env);
}

}
