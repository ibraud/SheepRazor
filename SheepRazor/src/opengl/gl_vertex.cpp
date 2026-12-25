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

	// The modes that need the normal in eye coordinates: sphere mapping, and
	// GL_NV_texgen_reflection's reflection vector and normal
	bool sphere = false, vector = false;
	for (int i = 0; i < 3; i++) {
		const TexGen &g = a.tu[u].texgen[i];
		if (g.on && g.mode == GL_SPHERE_MAP)
			sphere = true;
		if (g.on && (g.mode == GL_REFLECTION_MAP_NV || g.mode == GL_NORMAL_MAP_NV))
			vector = true;
	}
	float s = 0, t = 0, n[3] = {0, 0, 0}, refl[3] = {0, 0, 0};
	if (sphere || vector) {
		gl_texgen::eye_normal(mv.m, nrm, n);
		if (sphere)
			gl_texgen::sphere_map(eye, n, s, t);
		if (vector)
			gl_texgen::reflection(eye, n, refl);
	}
	for (int i = 0; i < 4; i++) {
		const TexGen &g = a.tu[u].texgen[i];
		if (!g.on)
			continue;
		switch (g.mode) {
		case GL_OBJECT_LINEAR:
			tex[i] = gl_texgen::plane(g.object_plane, pos);
			break;
		case GL_REFLECTION_MAP_NV:
			if (i < 3)
				tex[i] = refl[i];
			break;
		case GL_NORMAL_MAP_NV:
			if (i < 3)
				tex[i] = n[i];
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
	v.edge = c->a.k.edge_flag != 0;
	// The current secondary colour, which an array's element may replace
	// (array_element); lighting makes its own (light_vtx)
	if (c->a.color_sum && !c->a.lit.lighting)
		for (int i = 0; i < 3; i++)
			v.sec[i] = clamp01(c->a.secondary[i]);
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
			(u == 0 ? v.r : v.r1) = in[2];
		} else {
			float t[4];
			transform(c->stacks[2 + u].back(), in, t);
			stq[0] = t[0];
			stq[1] = t[1];
			stq[2] = t[3];
			(u == 0 ? v.r : v.r1) = t[2];
		}
	}
}

// The lit colours of a vertex at object position pos, with normal nrm, in
// place of cur, the colour it would have had (colour material tracks it);
// the back ones into b, where it is not NULL
static void light_vtx(Context *c, const float *pos, const float *nrm, const float *cur, Vtx &v, VtxBack *b)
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
	float front[4], back[4], back_sec[3];
	// glFeedbackBuffer gives the colours as lit, before they are clamped
	// (the secondary colours only where lighting makes them: see sum_wanted)
	const bool sec = c->a.lit.separate_specular;
	if (sec)
		light::vertex_colour_as<true>(c->a.lit, eye, n, cur, front, back, c->rm.mode != GL_FEEDBACK, v.sec, back_sec);
	else
		light::vertex_colour_as<false>(c->a.lit, eye, n, cur, front, back, c->rm.mode != GL_FEEDBACK, NULL, NULL);
	memcpy(v.col, front, sizeof(v.col));
	if (b) {
		memcpy(b->col, back, sizeof(b->col));
		if (sec)
			memcpy(b->sec, back_sec, sizeof(b->sec));
	}
}

// A vertex from the current values and a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v,
	VtxBack *back)
{
	transform(get_mvp(c), pos, v.c);
	float eye[4];
	transform(c->stacks[0].back(), pos, eye);
	v.ez = eye[2];
	vtx_attribs(c, pos, nrm, col, tex, v);
	if (c->a.lit.lighting)
		light_vtx(c, pos, nrm, col, v, back);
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
	float sec[3];
	bool has_sec;		// The secondary colour array gave sec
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
	e.has_sec = c->ca.secondary.on && c->ca.secondary.size == 3 && read_array(c->ca.secondary, i, e.sec, true);
}

// An element's secondary colour in place of the current one, where lighting makes none
static inline void element_secondary(Context *c, const ElementAttribs &e, Vtx &v)
{
	if (e.has_sec && c->a.color_sum && !c->a.lit.lighting)
		for (int k = 0; k < 3; k++)
			v.sec[k] = clamp01(e.sec[k]);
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
	if (e.has_sec)
		memcpy(c->a.secondary, e.sec, sizeof(e.sec));
}

// Element i of the enabled arrays; false if there is no vertex. 'back' is
// as make_vtx's.
static bool array_element(Context *c, int i, Vtx &v, bool update_current, VtxBack *back = NULL)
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
		make_vtx(c, pos, e.nrmp, e.colp, e.texp, v, back);
		element_secondary(c, e, v);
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
		light_vtx(c, pos, e.nrmp, e.colp, v, back);
	element_secondary(c, e, v);
	return true;
}

static ArrayPtr *client_array(Context *c, uint32 array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return &c->ca.vertex;
	case GL_COLOR_ARRAY: return &c->ca.color;
	case GL_TEXTURE_COORD_ARRAY: return &c->ca.texcoord[c->ca.client_unit];
	case GL_NORMAL_ARRAY: return &c->ca.normal;
	case GL_INDEX_ARRAY: return &c->ca.index;
	case GL_EDGE_FLAG_ARRAY: return &c->ca.edge_flag;
	case GL_SECONDARY_COLOR_ARRAY_EXT: return &c->ca.secondary;
	}
	return NULL;
}

// --- glBegin to glEnd ---
//
// The vertices wait in c->prim for glEnd, which draws them. A program may
// give any number, so prim has a size (prim_most), and when it is full
// what it holds is drawn and the vertices that the rest of the primitive
// still needs are kept: a strip's last two, a fan's first and last, a line
// strip's last, and a line loop's first besides, for the line that closes
// it. The parts drawn are the triangles and lines the whole would have
// given, in their order: a triangle strip is parted at an even vertex so
// that its triangles keep their winding, and a line strip's stipple and
// feedback tokens go on (draw_prims' 'cont'). A polygon is one shape and
// is not parted: prim grows for it, and where there is no memory the
// polygon is not drawn and the error is GL_OUT_OF_MEMORY.

size_t prim_most = 6144;
// glDrawArrays and glDrawElements of more vertices than this go the same
// way, a vertex at a time, so that theirs and their triangles keep to a
// size too; of fewer, all are worked out and drawn at once
size_t array_most = 65536;
const size_t PRIM_LEAST = 8;			// Room enough for every mode to be parted

// Room in c->prim for n vertices: false, and GL_OUT_OF_MEMORY, without it
static bool prim_room(Context *c, size_t n)
{
	try {
		c->prim.reserve(n);
		if (two_sided(c->a))
			c->prim_back.reserve(c->prim.capacity());
	} catch (const std::bad_alloc &) {
		set_error(c, GL_OUT_OF_MEMORY);
		c->prim_lost = true;
		c->prim.clear();
		c->prim_back.clear();
		return false;
	}
	return true;
}

// Draws what can be drawn of the vertices so far and keeps those that the
// ones to come are put together with
static void draw_part(Context *c)
{
	std::vector<Vtx> &p = c->prim;
	std::vector<VtxBack> &b = c->prim_back;
	const size_t n = p.size();
	const bool backs = b.size() == n;
	uint32 mode = c->prim_mode;
	size_t use = n, keep = n;			// Vertices drawn now; the first one kept
	switch (mode) {
	case GL_LINES: use = keep = n & ~(size_t)1; break;
	case GL_TRIANGLES: use = keep = n - n % 3; break;
	case GL_QUADS: use = keep = n & ~(size_t)3; break;
	case GL_LINE_LOOP:
		if (!c->prim_cont)
			c->prim_first = p[0];
		mode = GL_LINE_STRIP;			// glEnd closes it
		keep = n - 1;
		break;
	case GL_LINE_STRIP: keep = n - 1; break;
	case GL_TRIANGLE_STRIP:				// An even number, so that the next part starts on a triangle wound as the first
	case GL_QUAD_STRIP:
		use = n & ~(size_t)1;
		keep = use - 2;
		break;
	}
	draw_prims(c, mode, &p[0], (int)use, c->prim_cont, backs ? &b[0] : NULL);
	c->prim_cont = true;
	if (c->prim_mode == GL_TRIANGLE_FAN) {	// Its first and its last
		p[1] = p[n - 1];
		p.resize(2);
		if (backs) {
			b[1] = b[n - 1];
			b.resize(2);
		}
	} else {
		p.erase(p.begin(), p.begin() + keep);
		if (backs)
			b.erase(b.begin(), b.begin() + keep);
	}
}

// The back colours of c->prim's vertices, or NULL where they have none
static inline const VtxBack *prim_backs(Context *c)
{
	return !c->prim.empty() && c->prim_back.size() == c->prim.size() ? &c->prim_back[0] : NULL;
}

bool prim_full(Context *c)
{
	if (c->prim_lost)
		return false;
	const size_t n = c->prim.size();
	if (n < PRIM_LEAST)
		return prim_room(c, prim_most > PRIM_LEAST ? prim_most : PRIM_LEAST);
	if (c->prim_mode == GL_POLYGON)
		return prim_room(c, n * 2);
	draw_part(c);
	return true;
}

// What glBegin does to c->prim, and glEnd
static void begin_prims(Context *c, uint32 mode)
{
	c->prim_mode = mode;
	c->prim.clear();
	c->prim_back.clear();
	c->prim_cont = c->prim_lost = false;
	// prim_back has room for as many as prim, so that add_vertex() needs
	// to look at prim's room only
	if (two_sided(c->a) && c->prim_back.capacity() < c->prim.capacity())
		prim_room(c, c->prim.capacity());
}

static void end_prims(Context *c)
{
	if (c->prim_lost || c->prim.empty())
		return;
	if (!c->prim_cont) {
		draw_prims(c, c->prim_mode, &c->prim[0], (int)c->prim.size(), false, prim_backs(c));
		return;
	}
	// The last part of a primitive drawn in parts
	uint32 mode = c->prim_mode;
	if (mode == GL_LINE_LOOP) {
		mode = GL_LINE_STRIP;
		if (c->prim.size() == c->prim.capacity() && !prim_room(c, c->prim.size() + 1))
			return;
		c->prim.push_back(c->prim_first);		// Lines, which take no back colours
	}
	draw_prims(c, mode, &c->prim[0], (int)c->prim.size(), true, prim_backs(c));
}

static uint32 on_Begin(Context *c, int, const Arg *a)
{
	if (a[0].u > GL_POLYGON) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	c->in_begin = true;
	begin_prims(c, a[0].u);
	return 0;
}

static uint32 on_End(Context *c, int, const Arg *)
{
	if (!c->in_begin) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	c->in_begin = false;
	end_prims(c);
	return 0;
}

static uint32 on_ArrayPointer(Context *c, int f, const Arg *a)
{
	ArrayPtr &p = f == F_glVertexPointer ? c->ca.vertex : f == F_glColorPointer ? c->ca.color
		: f == F_glSecondaryColorPointerEXT ? c->ca.secondary : c->ca.texcoord[c->ca.client_unit];
	p.size = (int32)a[0].u;
	p.type = a[1].u;
	p.set_stride((int32)a[2].u);
	p.ptr = a[3].u;
	return 0;
}

static uint32 on_NormalPointer(Context *c, int, const Arg *a)
{
	c->ca.normal.size = 3;
	c->ca.normal.type = a[0].u;
	c->ca.normal.set_stride((int32)a[1].u);
	c->ca.normal.ptr = a[2].u;
	return 0;
}

static uint32 on_ClientState(Context *c, int f, const Arg *a)
{
	ArrayPtr *p = client_array(c, a[0].u);
	if (p)
		p->on = f == F_glEnableClientState;
	return 0;
}

static uint32 on_ArrayElement(Context *c, int, const Arg *a)
{
	Vtx v;
	VtxBack b, *back = two_sided(c->a) ? &b : NULL;
	const bool ok = array_element(c, (int32)a[0].u, v, true, back);
	if (ok && c->in_begin)
		add_vertex(c, v, back);
	return 0;
}

static uint32 on_DrawArrays(Context *c, int, const Arg *a)
{
	const int first = (int32)a[1].u, count = (int32)a[2].u;
	if (count <= 0 || first < 0)
		return 0;
	if ((size_t)count > array_most && a[0].u <= GL_POLYGON) {
		begin_prims(c, a[0].u);
		VtxBack b, *back = two_sided(c->a) ? &b : NULL;
		for (int i = 0; i < count && !c->prim_lost; i++) {
			Vtx v;
			if (array_element(c, first + i, v, false, back))
				add_vertex(c, v, back);
		}
		end_prims(c);
		return 0;
	}
	const bool two = two_sided(c->a);
	c->verts.resize(count);
	if (two)
		c->verts_back.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++)
		if (array_element(c, first + i, c->verts[n], false, two ? &c->verts_back[n] : NULL))
			n++;
	draw_prims(c, a[0].u, &c->verts[0], n, false, two ? &c->verts_back[0] : NULL);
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
	if ((size_t)count > array_most && mode <= GL_POLYGON) {
		begin_prims(c, mode);
		VtxBack b, *back = two_sided(c->a) ? &b : NULL;
		for (int i = 0; i < count && !c->prim_lost; i++) {
			Vtx v;
			if (array_element(c, (int)read_index(p, size, i), v, false, back))
				add_vertex(c, v, back);
		}
		end_prims(c);
		return 0;
	}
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
	const bool two = two_sided(c->a);
	c->verts.resize(count);
	if (two)
		c->verts_back.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++) {
		int &s = slot[idx[i] - lo];
		if (s == -2)
			continue;			// Not there
		if (s >= 0) {
			if (two)
				c->verts_back[n] = c->verts_back[s];
			c->verts[n++] = c->verts[s];
			continue;
		}
		if (array_element(c, (int)idx[i], c->verts[n], false, two ? &c->verts_back[n] : NULL))
			s = n++;
		else
			s = -2;
	}
	draw_prims(c, mode, &c->verts[0], n, false, two ? &c->verts_back[0] : NULL);
	return 0;
}

// glInterleavedArrays: the arrays of one of the fourteen formats, from
// GL_V2F on: how many texture coordinates, colour components (as unsigned
// bytes or floats) and position coordinates, and whether there is a normal
static uint32 on_InterleavedArrays(Context *c, int, const Arg *a)
{
	static const struct { uint8 tex, col, col_bytes, nrm, pos; } formats[14] = {
		{0, 0, 0, 0, 2}, {0, 0, 0, 0, 3}, {0, 4, 1, 0, 2}, {0, 4, 1, 0, 3}, {0, 3, 0, 0, 3}, {0, 0, 0, 1, 3},
		{0, 4, 0, 1, 3}, {2, 0, 0, 0, 3}, {4, 0, 0, 0, 4}, {2, 4, 1, 0, 3}, {2, 3, 0, 0, 3}, {2, 0, 0, 1, 3},
		{2, 4, 0, 1, 3}, {4, 4, 0, 1, 4}
	};
	const uint32 i = a[0].u - GL_V2F;
	if (i >= 14)
		return 0;
	const int tex = formats[i].tex * 4;
	const int col = formats[i].col_bytes ? 4 : formats[i].col * 4;	// Four bytes take the room of one float
	const int nrm = formats[i].nrm * 12;
	const int32 stride = (int32)a[1].u ? (int32)a[1].u : tex + col + nrm + formats[i].pos * 4;
	ClientAttribs &ca = c->ca;
	ArrayPtr &t = ca.texcoord[ca.client_unit];
	ca.edge_flag.on = ca.index.on = ca.secondary.on = false;
	t.on = tex != 0;
	if (tex) {
		t.size = formats[i].tex;
		t.type = GL_FLOAT;
		t.stride = stride;
		t.ptr = a[2].u;
	}
	ca.color.on = col != 0;
	if (col) {
		ca.color.size = formats[i].col;
		ca.color.type = formats[i].col_bytes ? GL_UNSIGNED_BYTE : GL_FLOAT;
		ca.color.stride = stride;
		ca.color.ptr = a[2].u + tex;
	}
	ca.normal.on = nrm != 0;
	if (nrm) {
		ca.normal.type = GL_FLOAT;
		ca.normal.stride = stride;
		ca.normal.ptr = a[2].u + tex + col;
	}
	ca.vertex.on = true;
	ca.vertex.size = formats[i].pos;
	ca.vertex.type = GL_FLOAT;
	ca.vertex.stride = stride;
	ca.vertex.ptr = a[2].u + tex + col + nrm;
	return 0;
}

// glDrawRangeElements (2.8) is glDrawElements with a promise: every index is
// from start to end. Indices outside are not an error (what they draw is
// undefined; here they are drawn). on_DrawElements finds the range that is
// used itself, so the promise saves nothing. Apple's 1.2.4 exported the
// call and did nothing in it.
static uint32 on_DrawRangeElements(Context *c, int, const Arg *a)
{
	const Arg b[4] = {a[0], a[3], a[4], a[5]};
	return on_DrawElements(c, F_glDrawElements, b);
}

// EXT_draw_range_elements' name for it: the call made again, so that its
// checks run and a display list keeps what it draws
static uint32 on_DrawRangeElementsEXT(Context *c, int, const Arg *a)
{
	return ContextCall(c, F_glDrawRangeElements, a);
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
	if (f == F_glRectdv || f == F_glRectfv || f == F_glRectiv || f == F_glRectsv) {
		// Two corners, each behind a pointer
		const uint32 type = f == F_glRectdv ? GL_DOUBLE : f == F_glRectfv ? GL_FLOAT : f == F_glRectiv ? GL_INT : GL_SHORT;
		const int size = type_size(type);
		for (int k = 0; k < 2; k++) {
			if (a[k].u == 0 || !readable(a[k].u, 2 * size))
				return 0;
			const uint8 *p = host_addr(a[k].u);
			r[2 * k] = read_value(p, type, false);
			r[2 * k + 1] = read_value(p + size, type, false);
		}
	} else
		for (int i = 0; i < 4; i++)
			r[i] = fl ? (float)a[i].d : (float)(f == F_glRects ? (int16)a[i].u : (int32)a[i].u);
	Vtx v[4];
	VtxBack b[4];
	const bool two = two_sided(c->a);
	const float xs[4] = {r[0], r[2], r[2], r[0]}, ys[4] = {r[1], r[1], r[3], r[3]};
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	for (int i = 0; i < 4; i++) {
		const float pos[4] = {xs[i], ys[i], 0, 1};
		make_vtx(c, pos, c->a.normal, c->a.color, cur, v[i], two ? &b[i] : NULL);
	}
	draw_prims(c, GL_POLYGON, v, 4, false, two ? b : NULL);
	return 0;
}

const CallEntry vertex_calls[] = {
	{F_glBegin, on_Begin},
	{F_glEnd, on_End},
	{F_glVertexPointer, on_ArrayPointer},
	{F_glColorPointer, on_ArrayPointer},
	{F_glSecondaryColorPointerEXT, on_ArrayPointer},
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
	{F_glRectdv, on_Rect},
	{F_glRectfv, on_Rect},
	{F_glRectiv, on_Rect},
	{F_glRectsv, on_Rect},
	{F_glDrawRangeElements, on_DrawRangeElements},
	{F_glDrawRangeElementsEXT, on_DrawRangeElementsEXT},
	{-1, NULL}
};

}	// namespace gl
