/*
 *  gl_vertex.cpp - Vertices: transformation, texture coordinates, lighting; arrays, glBegin and glEnd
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
#include "gl_texgen.h"

namespace gl {

// --- Vertices ---


// Whether any of s, t, r and q is generated
static bool texgen_on(const Context *c, int u)
{
	for (int i = 0; i < 4; i++)
		if (c->a.tu[u].texgen[i].on)
			return true;
	return false;
}

// Replaces the generated coordinates in tex (s, t, r, q) with the values
// glTexGen gives them, from the object coordinates pos and the object
// normal nrm. OpenGL 1.1, section 2.10. Sphere mapping gives s and t; a
// coordinate it is set for keeps its current value in r and q, which the
// spec does not define for it.
static void gen_texcoords(Context *c, int u, const float *pos, const float *nrm, float *tex)
{
	const Attribs &a = c->a;
	const Matrix &mv = c->stacks[0].back();
	float eye[4];
	transform(mv, pos, eye);

	bool sphere = false;
	for (int i = 0; i < 2; i++)
		if (a.tu[u].texgen[i].on && a.tu[u].texgen[i].mode == GL_SPHERE_MAP)
			sphere = true;
	float s = 0, t = 0;
	if (sphere) {
		float n[3];
		gl_texgen::eye_normal(mv.m, nrm, n);
		gl_texgen::sphere_map(eye, n, s, t);
	}
	for (int i = 0; i < 4; i++) {
		const TexGen &g = a.tu[u].texgen[i];
		if (!g.on)
			continue;
		switch (g.mode) {
		case GL_OBJECT_LINEAR:
			tex[i] = gl_texgen::plane(g.object_plane, pos);
			break;
		case GL_EYE_LINEAR:
			tex[i] = gl_texgen::plane(g.eye_plane, eye);
			break;
		case GL_SPHERE_MAP:
			if (i == 0)
				tex[0] = s;
			else if (i == 1)
				tex[1] = t;
			break;
		}
	}
}

// A vertex's colour and the texture coordinates of both units. pos and nrm
// are the object coordinates and normal, for texture coordinate generation.
static void vtx_attribs(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	for (int i = 0; i < 4; i++)
		v.col[i] = clamp01(col[i]);
	memcpy(v.bcol, v.col, sizeof(v.bcol));
	for (int u = 0; u < MAX_UNITS; u++) {
		float gen[4];
		const float *in = tex[u];
		if (texgen_on(c, u)) {
			memcpy(gen, tex[u], sizeof(gen));
			gen_texcoords(c, u, pos, nrm, gen);
			in = gen;
		}
		// s, t and q are interpolated across a primitive and divided at each
		// pixel. Engines that transform their own vertices give positions
		// already projected and 1/w in q, for textures in perspective.
		float *stq = u == 0 ? v.stq : v.st1;
		if (c->texture_identity[u]) {
			stq[0] = in[0];
			stq[1] = in[1];
			stq[2] = in[3];
		} else {
			float t[4];
			transform(c->stacks[2 + u].back(), in, t);
			stq[0] = t[0];
			stq[1] = t[1];
			stq[2] = t[3];
		}
	}
}

// The lit colours of a vertex at object position pos, with normal nrm, in
// place of cur, the colour it would have had (colour material tracks it)
static void light_vtx(Context *c, const float *pos, const float *nrm, const float *cur, Vtx &v)
{
	const Matrix &mv = c->stacks[0].back();
	float e[4];
	transform(mv, pos, e);
	const float w = e[3] != 0 ? e[3] : 1;
	const float eye[3] = {e[0] / w, e[1] / w, e[2] / w};
	float n[3];
	light::transform_normal(mv.m, nrm, n, c->a.normalize);
	if (c->a.rescale_normal && !c->a.normalize) {
		const float k = light::rescale_factor(mv.m);
		n[0] *= k; n[1] *= k; n[2] *= k;
	}
	float front[4], back[4];
	light::vertex_colour(c->a.lit, eye, n, cur, front, back);
	memcpy(v.col, front, sizeof(v.col));
	memcpy(v.bcol, back, sizeof(v.bcol));
}

// A vertex from the current values and a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	transform(get_mvp(c), pos, v.c);
	float eye[4];
	transform(c->stacks[0].back(), pos, eye);
	v.ez = eye[2];
	vtx_attribs(c, pos, nrm, col, tex, v);
	if (c->a.lit.lighting)
		light_vtx(c, pos, nrm, col, v);
}

// Components of an array's element; false if the guest's memory is not there
static bool read_array(const ArrayPtr &p, int i, float *out, bool normalize)
{
	const int size = type_size(p.type);
	const uint32 addr = p.ptr + (uint32)i * p.step();
	if (size == 0 || !readable(addr, p.size * size))
		return false;
	const uint8 *src = host_addr(addr);
	if (p.type == GL_FLOAT)
		for (int k = 0; k < p.size; k++)
			out[k] = bef(src + 4 * k);
	else
		for (int k = 0; k < p.size; k++)
			out[k] = read_value(src + k * size, p.type, normalize);
	return true;
}

// What the enabled arrays give an element besides its position. Each
// pointer is to the value read here, or to the current one where the array
// is off or its memory is not there.
struct ElementAttribs {
	float col[4], tex[MAX_UNITS][4], nrm[4];
	const float *colp, *nrmp, *texp[MAX_UNITS];
};

static void read_attribs(Context *c, int i, bool want_normal, ElementAttribs &e)
{
	e.colp = c->a.color;
	e.nrmp = c->a.normal;
	e.nrm[0] = e.nrm[1] = e.nrm[2] = e.nrm[3] = 0;
	if (c->ca.color.on) {
		e.col[3] = 1;
		if (read_array(c->ca.color, i, e.col, true))
			e.colp = e.col;
	}
	for (int u = 0; u < MAX_UNITS; u++) {
		e.texp[u] = c->a.tu[u].texcoord;
		if (c->ca.texcoord[u].on) {
			e.tex[u][1] = e.tex[u][2] = 0;
			e.tex[u][3] = 1;
			if (read_array(c->ca.texcoord[u], i, e.tex[u], false))
				e.texp[u] = e.tex[u];
		}
	}
	if (c->ca.normal.on && want_normal && read_array(c->ca.normal, i, e.nrm, true))
		e.nrmp = e.nrm;
}

// glArrayElement: what the arrays gave becomes the current colour, texture
// coordinates and normal
static void set_current(Context *c, const ElementAttribs &e)
{
	if (e.colp == e.col) {
		memcpy(c->a.color, e.col, sizeof(e.col));
		light::track_colour(c->a.lit, c->a.color);
	}
	for (int u = 0; u < MAX_UNITS; u++)
		if (e.texp[u] == e.tex[u])
			memcpy(c->a.tu[u].texcoord, e.tex[u], sizeof(e.tex[u]));
	if (e.nrmp == e.nrm)
		memcpy(c->a.normal, e.nrm, sizeof(c->a.normal));
}

// Element i of the enabled arrays; false if there is no vertex
static bool array_element(Context *c, int i, Vtx &v, bool update_current)
{
	// The normal is needed for texture coordinate generation and lighting,
	// and it is the current normal when update_current says so
	const bool gen = texgen_on(c, 0) || texgen_on(c, 1);
	const bool lit = c->a.lit.lighting;
	ElementAttribs e;
	read_attribs(c, i, gen || lit || update_current, e);
	if (update_current)
		set_current(c, e);
	if (!c->ca.vertex.on)
		return false;

	// Positions of locked arrays are transformed once; texture coordinate
	// generation and lighting need the position itself, so it is read then
	float pos[4] = {0, 0, 0, 1};
	const int k = i - c->lock_first;
	const bool locked = c->lock_count && k >= 0 && k < c->lock_count;
	const bool stale = locked && c->lock_serial[k] != c->mvp_serial;
	if (!locked || stale || gen || lit) {
		if (!read_array(c->ca.vertex, i, pos, false))
			return false;
	}
	if (!locked) {
		make_vtx(c, pos, e.nrmp, e.colp, e.texp, v);
		return true;
	}

	Vtx &cached = c->lock_cache[k];
	if (stale) {
		transform(get_mvp(c), pos, cached.c);
		float eye[4];
		transform(c->stacks[0].back(), pos, eye);
		cached.ez = eye[2];
		c->lock_serial[k] = c->mvp_serial;
	}
	memcpy(v.c, cached.c, sizeof(v.c));
	v.ez = cached.ez;
	vtx_attribs(c, pos, e.nrmp, e.colp, e.texp, v);
	if (lit)
		light_vtx(c, pos, e.nrmp, e.colp, v);
	return true;
}

static ArrayPtr *client_array(Context *c, uint32 array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return &c->ca.vertex;
	case GL_COLOR_ARRAY: return &c->ca.color;
	case GL_TEXTURE_COORD_ARRAY: return &c->ca.texcoord[c->ca.client_unit];
	case GL_NORMAL_ARRAY: return &c->ca.normal;
	}
	return NULL;
}

static uint32 on_Begin(Context *c, int, const Arg *a)
{
	if (a[0].u > GL_POLYGON) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	c->in_begin = true;
	c->prim_mode = a[0].u;
	c->prim.clear();
	return 0;
}

static uint32 on_End(Context *c, int, const Arg *)
{
	if (!c->in_begin) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	c->in_begin = false;
	if (!c->prim.empty())
		draw_prims(c, c->prim_mode, &c->prim[0], (int)c->prim.size());
	return 0;
}

static uint32 on_ArrayPointer(Context *c, int f, const Arg *a)
{
	ArrayPtr &p = f == F_glVertexPointer ? c->ca.vertex : f == F_glColorPointer ? c->ca.color
		: c->ca.texcoord[c->ca.client_unit];
	p.size = (int32)a[0].u;
	p.type = a[1].u;
	p.stride = (int32)a[2].u;
	p.ptr = a[3].u;
	if (p.size < 1 || p.size > 4 || type_size(p.type) == 0)
		set_error(c, GL_INVALID_VALUE);
	return 0;
}

static uint32 on_NormalPointer(Context *c, int, const Arg *a)
{
	c->ca.normal.size = 3;
	c->ca.normal.type = a[0].u;
	c->ca.normal.stride = (int32)a[1].u;
	c->ca.normal.ptr = a[2].u;
	return 0;
}

static uint32 on_ClientState(Context *c, int f, const Arg *a)
{
	ArrayPtr *p = client_array(c, a[0].u);
	if (p)
		p->on = f == F_glEnableClientState;
	if (f == F_glEnableClientState)
		c->a.enabled.insert(a[0].u);
	else
		c->a.enabled.erase(a[0].u);
	return 0;
}

static uint32 on_ArrayElement(Context *c, int, const Arg *a)
{
	Vtx v;
	const bool ok = array_element(c, (int32)a[0].u, v, true);
	if (ok && c->in_begin)
		c->prim.push_back(v);
	return 0;
}

static uint32 on_DrawArrays(Context *c, int, const Arg *a)
{
	const int first = (int32)a[1].u, count = (int32)a[2].u;
	if (count <= 0 || first < 0)
		return 0;
	c->verts.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++)
		if (array_element(c, first + i, c->verts[n], false))
			n++;
	draw_prims(c, a[0].u, &c->verts[0], n);
	return 0;
}

static uint32 on_DrawElements(Context *c, int, const Arg *a)
{
	const uint32 mode = a[0].u, type = a[2].u, indices = a[3].u;
	const int count = (int32)a[1].u;
	const int size = index_size(type);
	if (size == 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (count <= 0 || !readable(indices, count * size))
		return 0;
	const uint8 *p = host_addr(indices);
	std::vector<uint32> &idx = c->indices;
	idx.resize(count);
	uint32 lo = 0xffffffff, hi = 0;
	for (int i = 0; i < count; i++) {
		const uint32 index = read_index(p, size, i);
		idx[i] = index;
		if (index < lo) lo = index;
		if (index > hi) hi = index;
	}
	if (hi - lo >= 0x100000) {
		Note("glDrawElements indices from %u to %u", lo, hi);
		return 0;
	}
	// Each vertex once, however often it is used
	std::vector<int> &slot = c->slots;
	slot.assign(hi - lo + 1, -1);
	c->verts.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++) {
		int &s = slot[idx[i] - lo];
		if (s == -2)
			continue;			// Not there
		if (s >= 0) {
			c->verts[n++] = c->verts[s];
			continue;
		}
		if (array_element(c, (int)idx[i], c->verts[n], false))
			s = n++;
		else
			s = -2;
	}
	draw_prims(c, mode, &c->verts[0], n);
	return 0;
}

static uint32 on_InterleavedArrays(Context *c, int, const Arg *)
{
	Missing("glInterleavedArrays");
	return 0;
}

static uint32 on_LockArraysEXT(Context *c, int, const Arg *a)
{
	const int first = (int32)a[0].u, count = (int32)a[1].u;
	if (first < 0 || count <= 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	c->lock_first = first;
	c->lock_count = count;
	c->lock_cache.resize(count);
	c->lock_serial.assign(count, 0);
	return 0;
}

static uint32 on_UnlockArraysEXT(Context *c, int, const Arg *)
{
	c->lock_count = 0;
	return 0;
}

static uint32 on_Rect(Context *c, int f, const Arg *a)
{
	const bool fl = f == F_glRectf || f == F_glRectd;
	float r[4];
	for (int i = 0; i < 4; i++)
		r[i] = fl ? (float)a[i].d : (float)(f == F_glRects ? (int16)a[i].u : (int32)a[i].u);
	Vtx v[4];
	const float xs[4] = {r[0], r[2], r[2], r[0]}, ys[4] = {r[1], r[1], r[3], r[3]};
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	for (int i = 0; i < 4; i++) {
		const float pos[4] = {xs[i], ys[i], 0, 1};
		make_vtx(c, pos, c->a.normal, c->a.color, cur, v[i]);
	}
	draw_prims(c, GL_POLYGON, v, 4);
	return 0;
}

const CallEntry vertex_calls[] = {
	{F_glBegin, on_Begin},
	{F_glEnd, on_End},
	{F_glVertexPointer, on_ArrayPointer},
	{F_glColorPointer, on_ArrayPointer},
	{F_glTexCoordPointer, on_ArrayPointer},
	{F_glNormalPointer, on_NormalPointer},
	{F_glEnableClientState, on_ClientState},
	{F_glDisableClientState, on_ClientState},
	{F_glArrayElement, on_ArrayElement},
	{F_glDrawArrays, on_DrawArrays},
	{F_glDrawElements, on_DrawElements},
	{F_glInterleavedArrays, on_InterleavedArrays},
	{F_glLockArraysEXT, on_LockArraysEXT},
	{F_glUnlockArraysEXT, on_UnlockArraysEXT},
	{F_glRectf, on_Rect},
	{F_glRectd, on_Rect},
	{F_glRecti, on_Rect},
	{F_glRects, on_Rect},
	{-1, NULL}
};

}	// namespace gl
