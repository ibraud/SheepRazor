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
	w.bcol = v.bcol;
	w.sec = v.sec;
	w.bsec = v.bsec;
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
		r.bcol[i] = a.bcol[i] + t * (b.bcol[i] - a.bcol[i]);
	}
	for (int i = 0; i < 3; i++) {
		r.stq[i] = a.stq[i] + t * (b.stq[i] - a.stq[i]);
		r.st1[i] = a.st1[i] + t * (b.st1[i] - a.st1[i]);
	}
	r.ez = a.ez + t * (b.ez - a.ez);
	r.r = a.r + t * (b.r - a.r);
	r.edge = a.edge;
	r.r1 = a.r1 + t * (b.r1 - a.r1);
	for (int i = 0; i < 3; i++) {
		r.sec[i] = a.sec[i] + t * (b.sec[i] - a.sec[i]);
		r.bsec[i] = a.bsec[i] + t * (b.bsec[i] - a.bsec[i]);
	}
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
		const float *sec = as.flat_sec ? as.flat_sec : as.back_sec ? w.bsec : w.sec;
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

// The colour of a polygon's corner: the front colour, or the back one for a
// back face. A flat polygon takes its provoking vertex's colour instead.
inline const float *corner_colour(const WinV &w, const Vtx *flat, bool back)
{
	if (flat)
		return back ? flat->bcol : flat->col;
	return back ? w.bcol : w.col;
}

// Points and lines, as Apple's renderer was measured to draw them (and as
// OpenGL 1.1's 3.3 and 3.4 say):
// - plain, they are whole pixels. The size or width is rounded to a whole
//   number, at least 1. A point is a square of that many pixels, centred
//   on the pixel it is in (odd sizes) or on the pixel corner nearest to it
//   (even ones). A line is that many pixels across in the direction it
//   runs least along, up or to the right of its own pixel by the half of
//   the width less one, rounded down, and the rest the other way.
// - smooth (GL_POINT_SMOOTH, GL_LINE_SMOOTH), a point is a disc and a line
//   a rectangle of the size or width given, and alpha falls from the
//   colour's to nothing over the pixel centred on the edge, which is the
//   coverage of a pixel there for an edge along the pixels. It shows where
//   the program blends by alpha, as such programs do.

// A whole number of pixels for a size or width
inline int whole_pixels(float size)
{
	const float n = floorf(size + 0.5f);
	return n < 1 ? 1 : n > 4096 ? 4096 : (int)n;
}

void emit_quad(Assembly &as, const WinV *q, const float *const *cols, const Env &env)
{
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(as, q[order[i]], cols[order[i]], env, 0);
}

// A smooth line: across it, three strips. alpha_at holds the alpha factor
// at the four distances.
void smooth_segment(Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env, float width)
{
	float dx = b.x - a.x, dy = b.y - a.y;
	const float len = sqrtf(dx * dx + dy * dy);
	if (len < 1e-6f)
		return;
	const float nx = -dy / len, ny = dx / len;
	const float hw = (width > 0 ? width : 1) * 0.5f;
	const float core = hw > 0.5f ? hw - 0.5f : 0, outer = hw + 0.5f;
	// A line thinner than a pixel covers that much of the pixel under it
	const float peak = hw < 0.5f ? hw * 2 : 1;
	const float clear_a[4] = {col_a[0], col_a[1], col_a[2], 0}, clear_b[4] = {col_b[0], col_b[1], col_b[2], 0};
	const float peak_a[4] = {col_a[0], col_a[1], col_a[2], col_a[3] * peak};
	const float peak_b[4] = {col_b[0], col_b[1], col_b[2], col_b[3] * peak};
	const float at[4] = {-outer, -core, core, outer};
	for (int k = 0; k < 3; k++) {
		if (at[k] == at[k + 1])
			continue;
		WinV q[4] = {a, a, b, b};
		q[0].x += nx * at[k]; q[0].y += ny * at[k];
		q[1].x += nx * at[k + 1]; q[1].y += ny * at[k + 1];
		q[2].x += nx * at[k + 1]; q[2].y += ny * at[k + 1];
		q[3].x += nx * at[k]; q[3].y += ny * at[k];
		const bool in0 = k != 0, in1 = k != 2;		// Whether each side of the strip is at full alpha
		const float *cols[4] = {in0 ? peak_a : clear_a, in1 ? peak_a : clear_a, in1 ? peak_b : clear_b, in0 ? peak_b : clear_b};
		emit_quad(as, q, cols, env);
	}
}

void draw_segment(const Attribs &st, Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env)
{
	if (st.line_smooth) {
		smooth_segment(as, a, b, col_a, col_b, env, st.line_width);
		return;
	}
	const int n = whole_pixels(st.line_width);
	const bool x_major = fabsf(b.x - a.x) >= fabsf(b.y - a.y);
	// From the near edge of the line's own pixel, less the pixels on that
	// side. The 64th keeps a line along a pixel boundary in the pixel above.
	const float lo = -0.5f - (float)((n - 1) / 2) + 1.0f / 64, hi = lo + n;
	const float ox = x_major ? 0 : 1, oy = x_major ? 1 : 0;
	WinV q[4] = {a, a, b, b};
	q[0].x += ox * lo; q[0].y += oy * lo;
	q[1].x += ox * hi; q[1].y += oy * hi;
	q[2].x += ox * hi; q[2].y += oy * hi;
	q[3].x += ox * lo; q[3].y += oy * lo;
	const float *cols[4] = {col_a, col_a, col_b, col_b};
	emit_quad(as, q, cols, env);
}

// A smooth point: a disc at full alpha to half a pixel inside the radius,
// and a ring round it that fades out to half a pixel beyond
void smooth_point(const Attribs &st, Assembly &as, const WinV &p, const float *col, const Env &env)
{
	const float r = (st.point_size > 0 ? st.point_size : 1) * 0.5f;
	const float core = r > 0.5f ? r - 0.5f : 0, outer = r + 0.5f;
	const float peak = r < 0.5f ? r * 2 : 1;
	const float full[4] = {col[0], col[1], col[2], col[3] * peak}, clear[4] = {col[0], col[1], col[2], 0};
	const int steps = r < 4 ? 16 : r < 16 ? 32 : 64;
	float cx = 1, cy = 0;
	for (int i = 1; i <= steps; i++) {
		const float angle = 6.2831853f * i / steps;
		const float nx = i == steps ? 1 : cosf(angle), ny = i == steps ? 0 : sinf(angle);
		WinV c0 = p, c1 = p, o0 = p, o1 = p;
		c0.x += cx * core; c0.y += cy * core;
		c1.x += nx * core; c1.y += ny * core;
		o0.x += cx * outer; o0.y += cy * outer;
		o1.x += nx * outer; o1.y += ny * outer;
		if (core > 0) {
			emit(as, p, full, env, 0);
			emit(as, c0, full, env, 0);
			emit(as, c1, full, env, 0);
		}
		const WinV q[4] = {c0, o0, o1, c1};
		const float *cols[4] = {full, clear, clear, full};
		emit_quad(as, q, cols, env);
		cx = nx;
		cy = ny;
	}
}

void draw_point_win(const Attribs &st, Assembly &as, const WinV &p, const float *col, const Env &env)
{
	if (st.point_smooth) {
		smooth_point(st, as, p, col, env);
		return;
	}
	const int n = whole_pixels(st.point_size);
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
// are set. A bit is for 'repeat' pixels along the line's longer side, and
// as.stipple counts the pixels so far: on across the lines of a strip.
void draw_stippled(const Attribs &st, Assembly &as, const WinV &a, const WinV &b, const float *col_a, const float *col_b,
	const Env &env)
{
	const float dx = fabsf(b.x - a.x), dy = fabsf(b.y - a.y);
	const int n = (int)((dx > dy ? dx : dy) + 0.5f);
	int start = -1;
	for (int i = 0; i <= n; i++) {
		const bool on = i < n && ((st.line_pattern >> (((as.stipple + i) / st.line_repeat) & 15)) & 1);
		if (on && start < 0)
			start = i;
		if (on || start < 0)
			continue;
		// Pixels start to i - 1: the ends are a part of the way along, and so are their colours
		const float t0 = (float)start / n, t1 = (float)i / n;
		WinV p0 = a, p1 = a;
		const float *fa = &a.x, *fb = &b.x;
		float *f0 = &p0.x, *f1 = &p1.x;
		for (size_t k = 0; k < offsetof(WinV, col) / sizeof(float); k++) {
			f0[k] = fa[k] + (fb[k] - fa[k]) * t0;
			f1[k] = fa[k] + (fb[k] - fa[k]) * t1;
		}
		float c0[4], c1[4];
		for (int k = 0; k < 4; k++) {
			c0[k] = col_a[k] + (col_b[k] - col_a[k]) * t0;
			c1[k] = col_a[k] + (col_b[k] - col_a[k]) * t1;
		}
		draw_segment(st, as, p0, p1, c0, c1, env);
		start = -1;
	}
	as.stipple += n;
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
	const WinV &wa = wv[0], &wb = wv[1];
	if (st.line_stipple)
		draw_stippled(st, as, wa, wb, flat ? flat : a.col, flat ? flat : b.col, env);
	else
		draw_segment(st, as, wa, wb, flat ? flat : a.col, flat ? flat : b.col, env);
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

// A polygon in clip coordinates; flat is the colour of all of it, or NULL
// all_edges: every edge is a boundary, as in strips and fans, whatever
// glEdgeFlag said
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

	std::vector<WinV> &win = as.win;
	win.clear();
	if (clip) {
		if (!clip_polygon(as, in, n, env))
			return;
		// The colours point into clip_a, which stays put until the next polygon
		const std::vector<Vtx> &src = as.clip_a;
		win.resize(src.size());
		for (size_t i = 0; i < src.size(); i++)
			to_window(st, src[i], win[i]);
	} else {
		win.resize(n);
		for (int i = 0; i < n; i++)
			to_window(st, *in[i], win[i]);
	}
	const int m = (int)win.size();
	projective(&win[0], m, env);

	const bool front = faces_front(st, &win[0], m);
	if (st.cull) {
		const uint32 cm = st.cull_mode;
		if (cm == GL_FRONT_AND_BACK || (cm == GL_FRONT && front) || (cm == GL_BACK && !front))
			return;
	}

	const bool back = !front;
	// The secondary colour goes as the colour does: the provoking vertex's
	// when flat, the back one's for a back face
	as.back_sec = back;
	as.flat_sec = flat ? (back ? flat->bsec : flat->sec) : NULL;
	const uint32 mode = st.polygon_mode[front ? 0 : 1];
	const float z_offset = polygon_offset(st, mode, &win[0], m);
	if (mode == GL_LINE) {
		for (int i = 0; i < m; i++) {
			if (!all_edges && !(clip ? as.clip_a[i].edge : in[i]->edge))
				continue;
			WinV a = win[i], b = win[(i + 1) % m];
			a.z += z_offset;
			b.z += z_offset;
			draw_segment(st, as, a, b, corner_colour(a, flat, back), corner_colour(b, flat, back), env);
		}
		return;
	}
	if (mode == GL_POINT) {
		for (int i = 0; i < m; i++) {
			if (!all_edges && !(clip ? as.clip_a[i].edge : in[i]->edge))
				continue;
			WinV p = win[i];
			p.z += z_offset;
			draw_point_win(st, as, p, corner_colour(p, flat, back), env);
		}
		return;
	}
	for (int i = 1; i + 1 < m; i++) {
		emit(as, win[0], corner_colour(win[0], flat, back), env, z_offset);
		emit(as, win[i], corner_colour(win[i], flat, back), env, z_offset);
		emit(as, win[i + 1], corner_colour(win[i + 1], flat, back), env, z_offset);
	}
}

}	// namespace

// The triangles of n vertices put together as glBegin's mode says, added to
// as.out in the target's pixels (as.height of them, y down)
void assemble(const Attribs &st, const Env &env, uint32 mode, const Vtx *v, int n, Assembly &as)
{
	const bool flat = st.shade_model == GL_FLAT;
	const Vtx *p[4];
	// Whose secondary colour emit_more() takes: draw_polygon says for polygons, the lines here
	as.flat_sec = NULL;
	as.back_sec = false;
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

}
