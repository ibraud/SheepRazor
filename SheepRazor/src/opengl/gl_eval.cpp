/*
 *  gl_eval.cpp - The evaluators of the OpenGL state machine
 *
 *  Part of SheepRazor
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  glMap1 and glMap2 keep Bezier control points; glEvalCoord, glEvalPoint
 *  and glEvalMesh make vertices from them, which go the way of glVertex's.
 *  OpenGL 1.1, section 5.1, except where Apple's OpenGL 1.2.4 was measured
 *  to differ:
 *   - glGetMap gives a glMap2's points with u running slowest (the
 *     specification does not say which runs slowest).
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "gl_calls.h"
#include "gl_guest.h"

namespace gl {

namespace {

// The values of each target, GL_MAP1_COLOR_4 to GL_MAP1_VERTEX_4
const int map_size[9] = {4, 1, 3, 1, 2, 3, 4, 3, 4};
enum { M_COLOR_4, M_INDEX, M_NORMAL, M_TEXTURE_1, M_TEXTURE_2, M_TEXTURE_3, M_TEXTURE_4, M_VERTEX_3, M_VERTEX_4 };

// A Bezier curve of 'order' points of k values, 'step' floats apart, at t
// in 0 to 1: de Casteljau's steps. With 'tangent', its derivative there
// too.
void curve(const float *p, int step, int order, int k, float t, float *out, float *tangent = NULL)
{
	float work[MAX_EVAL_ORDER][4];
	for (int i = 0; i < order; i++)
		for (int j = 0; j < k; j++)
			work[i][j] = p[i * step + j];
	for (int n = order - 1; n > 0; n--) {
		if (n == 1 && tangent)
			for (int j = 0; j < k; j++)
				tangent[j] = (order - 1) * (work[1][j] - work[0][j]);
		for (int i = 0; i < n; i++)
			for (int j = 0; j < k; j++)
				work[i][j] = work[i][j] + t * (work[i + 1][j] - work[i][j]);
	}
	if (order == 1 && tangent)
		for (int j = 0; j < k; j++)
			tangent[j] = 0;
	for (int j = 0; j < k; j++)
		out[j] = work[0][j];
}

// A map at (u, v), v unused for a glMap1's. du and dv: the derivatives
// with respect to the map's own 0 to 1.
void evaluate(const EvalMap &m, float u, float v, float *out, float *du = NULL, float *dv = NULL)
{
	const float s = (u - m.u[0]) / (m.u[1] - m.u[0]);
	if (m.order[1] == 1 && !dv) {
		curve(m.points.data(), m.k, m.order[0], m.k, s, out, du);
		return;
	}
	const float t = (v - m.v[0]) / (m.v[1] - m.v[0]);
	// Each row of v's points at t, then the curve of those at s
	float rows[MAX_EVAL_ORDER][4], slopes[MAX_EVAL_ORDER][4];
	for (int i = 0; i < m.order[0]; i++)
		curve(m.points.data() + i * m.order[1] * m.k, m.k, m.order[1], m.k, t, rows[i], dv ? slopes[i] : NULL);
	curve(rows[0], 4, m.order[0], m.k, s, out, du);
	if (dv)
		curve(slopes[0], 4, m.order[0], m.k, s, dv);
}

bool on(const Context *c, int dim, int which)
{
	return c->a.enabled.count((dim == 1 ? GL_MAP1_COLOR_4 : GL_MAP2_COLOR_4) + which) != 0;
}

// The vertex glEvalCoord makes at (u, v), from the enabled maps of 'dim'
// dimensions; false if no vertex map is on. The current colour, normal
// and texture coordinates stay as they are.
bool eval_vertex(Context *c, int dim, float u, float v, Vtx &out, VtxBack *back)
{
	const EvalMap *maps = dim == 1 ? c->map1 : c->map2;
	const int vertex = on(c, dim, M_VERTEX_4) ? M_VERTEX_4 : on(c, dim, M_VERTEX_3) ? M_VERTEX_3 : -1;
	if (vertex < 0)
		return false;
	float pos[4] = {0, 0, 0, 1}, du[4] = {0, 0, 0, 0}, dv[4] = {0, 0, 0, 0};
	const bool auto_normal = dim == 2 && c->a.enabled.count(GL_AUTO_NORMAL) != 0;
	evaluate(maps[vertex], u, v, pos, auto_normal ? du : NULL, auto_normal ? dv : NULL);

	float col[4], nrm[3], tex[4];
	memcpy(col, c->a.color, sizeof(col));
	memcpy(nrm, c->a.normal, sizeof(nrm));
	memcpy(tex, c->a.tu[0].texcoord, sizeof(tex));
	if (on(c, dim, M_COLOR_4))
		evaluate(maps[M_COLOR_4], u, v, col);
	if (auto_normal) {
		// The cross product of the surface's two tangents. With a fourth
		// coordinate they are those of x/w, y/w and z/w.
		if (vertex == M_VERTEX_4 && pos[3] != 0)
			for (int i = 0; i < 3; i++) {
				du[i] = (du[i] * pos[3] - pos[i] * du[3]) / (pos[3] * pos[3]);
				dv[i] = (dv[i] * pos[3] - pos[i] * dv[3]) / (pos[3] * pos[3]);
			}
		float n[3] = {du[1] * dv[2] - du[2] * dv[1], du[2] * dv[0] - du[0] * dv[2], du[0] * dv[1] - du[1] * dv[0]};
		const float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (len > 0)
			for (int i = 0; i < 3; i++)
				nrm[i] = n[i] / len;
	} else if (on(c, dim, M_NORMAL))
		evaluate(maps[M_NORMAL], u, v, nrm);
	for (int which = M_TEXTURE_4; which >= M_TEXTURE_1; which--)
		if (on(c, dim, which)) {		// The one of most coordinates
			tex[1] = tex[2] = 0;
			tex[3] = 1;
			evaluate(maps[which], u, v, tex);
			break;
		}
	const float *cur[MAX_UNITS] = {tex, c->a.tu[1].texcoord};
	make_vtx(c, pos, nrm, col, cur, out, back);
	return true;
}

// Grid point i of n from u1 to u2: the last is u2 itself
float grid_at(const float *domain, int n, int i)
{
	return i == n ? domain[1] : domain[0] + i * (domain[1] - domain[0]) / n;
}

// A mesh's vertices so far, with their back colours where two_sided()
struct List {
	std::vector<Vtx> v;
	std::vector<VtxBack> back;
};

void add(Context *c, List &list, int dim, float u, float v)
{
	Vtx x;
	VtxBack b, *back = two_sided(c->a) ? &b : NULL;
	if (eval_vertex(c, dim, u, v, x, back)) {
		list.v.push_back(x);
		if (back)
			list.back.push_back(b);
	}
}

void draw(Context *c, uint32 mode, List &list)
{
	if (!list.v.empty())
		draw_prims(c, mode, &list.v[0], (int)list.v.size(), false,
			list.back.size() == list.v.size() ? &list.back[0] : NULL);
	list.v.clear();
	list.back.clear();
}

}	// namespace

// The values a map target has, or 0 for a target that is none; dim says
// whether it is a glMap1's or a glMap2's
int map_values(uint32 target, int &dim)
{
	if (target >= GL_MAP1_COLOR_4 && target <= GL_MAP1_VERTEX_4) {
		dim = 1;
		return map_size[target - GL_MAP1_COLOR_4];
	}
	if (target >= GL_MAP2_COLOR_4 && target <= GL_MAP2_VERTEX_4) {
		dim = 2;
		return map_size[target - GL_MAP2_COLOR_4];
	}
	return 0;
}

// The maps a context starts with: one point each
void init_maps(Context *c)
{
	static const float first[9][4] = {{1, 1, 1, 1}, {1}, {0, 0, 1}, {0}, {0, 0}, {0, 0, 0}, {0, 0, 0, 1}, {0, 0, 0}, {0, 0, 0, 1}};
	for (int i = 0; i < 9; i++) {
		c->map1[i].k = c->map2[i].k = map_size[i];
		c->map1[i].points.assign(first[i], first[i] + map_size[i]);
		c->map2[i].points = c->map1[i].points;
	}
}

// --- Calls ---

// glMap1{fd}: target, u1, u2, stride, order, points
static uint32 on_Map1(Context *c, int f, const Arg *a)
{
	const bool dbl = f == F_glMap1d;
	int dim;
	const int k = map_values(a[0].u, dim);
	const int32 stride = (int32)a[3].u, order = (int32)a[4].u;
	if (k == 0 || dim != 1) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (c->active_unit != 0) {			// Maps are unit 0's (the ARB_multitexture changes to 5.1)
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	if (a[1].d == a[2].d || stride < k || order < 1 || order > MAX_EVAL_ORDER) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	const int size = dbl ? 8 : 4;
	if (a[5].u == 0 || !readable(a[5].u, ((order - 1) * stride + k) * size))
		return 0;
	const uint8 *p = host_addr(a[5].u);
	EvalMap &m = c->map1[a[0].u - GL_MAP1_COLOR_4];
	m.order[0] = order;
	m.order[1] = 1;
	m.u[0] = (float)a[1].d;
	m.u[1] = (float)a[2].d;
	m.points.resize(order * k);
	for (int i = 0; i < order; i++)
		for (int j = 0; j < k; j++) {
			const uint8 *q = p + (i * stride + j) * size;
			m.points[i * k + j] = dbl ? (float)bed(q) : bef(q);
		}
	return 0;
}

// glMap2{fd}: target, u1, u2, ustride, uorder, v1, v2, vstride, vorder, points
static uint32 on_Map2(Context *c, int f, const Arg *a)
{
	const bool dbl = f == F_glMap2d;
	int dim;
	const int k = map_values(a[0].u, dim);
	const int32 ustride = (int32)a[3].u, uorder = (int32)a[4].u, vstride = (int32)a[7].u, vorder = (int32)a[8].u;
	if (k == 0 || dim != 2) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (c->active_unit != 0) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	if (a[1].d == a[2].d || a[5].d == a[6].d || ustride < k || vstride < k || uorder < 1 || uorder > MAX_EVAL_ORDER
			|| vorder < 1 || vorder > MAX_EVAL_ORDER) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	const int size = dbl ? 8 : 4;
	if (a[9].u == 0 || !readable(a[9].u, ((uorder - 1) * ustride + (vorder - 1) * vstride + k) * size))
		return 0;
	const uint8 *p = host_addr(a[9].u);
	EvalMap &m = c->map2[a[0].u - GL_MAP2_COLOR_4];
	m.order[0] = uorder;
	m.order[1] = vorder;
	m.u[0] = (float)a[1].d;
	m.u[1] = (float)a[2].d;
	m.v[0] = (float)a[5].d;
	m.v[1] = (float)a[6].d;
	m.points.resize(uorder * vorder * k);
	for (int i = 0; i < uorder; i++)
		for (int j = 0; j < vorder; j++)
			for (int n = 0; n < k; n++) {
				const uint8 *q = p + (i * ustride + j * vstride + n) * size;
				m.points[(i * vorder + j) * k + n] = dbl ? (float)bed(q) : bef(q);
			}
	return 0;
}

// glGetMap{dfi}v: target, query, values
static uint32 on_GetMap(Context *c, int f, const Arg *a)
{
	int dim;
	const int k = map_values(a[0].u, dim);
	if (k == 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const EvalMap &m = dim == 1 ? c->map1[a[0].u - GL_MAP1_COLOR_4] : c->map2[a[0].u - GL_MAP2_COLOR_4];
	std::vector<float> v;
	switch (a[1].u) {
	case GL_COEFF:
		v = m.points;
		break;
	case GL_ORDER:
		v.push_back((float)m.order[0]);
		if (dim == 2)
			v.push_back((float)m.order[1]);
		break;
	case GL_DOMAIN:
		v.push_back(m.u[0]);
		v.push_back(m.u[1]);
		if (dim == 2) {
			v.push_back(m.v[0]);
			v.push_back(m.v[1]);
		}
		break;
	default:
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const int size = f == F_glGetMapdv ? 8 : 4;
	if (a[2].u == 0 || !readable(a[2].u, (uint32)v.size() * size))
		return 0;
	for (size_t i = 0; i < v.size(); i++) {
		const uint32 at = a[2].u + (uint32)i * size;
		if (f == F_glGetMapdv)
			write_double(at, v[i]);
		else if (f == F_glGetMapfv)
			write_float(at, v[i]);
		else
			WriteMacInt32(at, (uint32)gl_image::to_int32(floorf(v[i] + 0.5f)));
	}
	return 0;
}

static uint32 on_MapGrid1(Context *c, int, const Arg *a)
{
	if ((int32)a[0].u <= 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	c->a.k.grid1_n = (int32)a[0].u;
	c->a.k.grid1[0] = (float)a[1].d;
	c->a.k.grid1[1] = (float)a[2].d;
	return 0;
}

static uint32 on_MapGrid2(Context *c, int, const Arg *a)
{
	if ((int32)a[0].u <= 0 || (int32)a[3].u <= 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	c->a.k.grid2_n[0] = (int32)a[0].u;
	c->a.k.grid2[0] = (float)a[1].d;
	c->a.k.grid2[1] = (float)a[2].d;
	c->a.k.grid2_n[1] = (int32)a[3].u;
	c->a.k.grid2[2] = (float)a[4].d;
	c->a.k.grid2[3] = (float)a[5].d;
	return 0;
}

// A vertex of glEvalCoord or glEvalPoint: between glBegin and glEnd only
static void eval_coord(Context *c, int dim, float u, float v)
{
	Vtx x;
	VtxBack b, *back = two_sided(c->a) ? &b : NULL;
	if (c->in_begin && eval_vertex(c, dim, u, v, x, back))
		add_vertex(c, x, back);
}

static uint32 on_EvalCoord(Context *c, int f, const Arg *a)
{
	float v[2] = {0, 0};
	switch (f) {
	case F_glEvalCoord1d: case F_glEvalCoord1f: v[0] = (float)a[0].d; break;
	case F_glEvalCoord2d: case F_glEvalCoord2f: v[0] = (float)a[0].d; v[1] = (float)a[1].d; break;
	default: {
		const bool dbl = f == F_glEvalCoord1dv || f == F_glEvalCoord2dv;
		const int n = f == F_glEvalCoord1dv || f == F_glEvalCoord1fv ? 1 : 2;
		if (a[0].u == 0 || !readable(a[0].u, n * (dbl ? 8 : 4)))
			return 0;
		const uint8 *p = host_addr(a[0].u);
		for (int i = 0; i < n; i++)
			v[i] = dbl ? (float)bed(p + 8 * i) : bef(p + 4 * i);
		break;
	}
	}
	const bool one = f == F_glEvalCoord1d || f == F_glEvalCoord1f || f == F_glEvalCoord1dv || f == F_glEvalCoord1fv;
	eval_coord(c, one ? 1 : 2, v[0], v[1]);
	return 0;
}

static uint32 on_EvalPoint(Context *c, int f, const Arg *a)
{
	const Kept &k = c->a.k;
	if (f == F_glEvalPoint1)
		eval_coord(c, 1, grid_at(k.grid1, k.grid1_n, (int32)a[0].u), 0);
	else
		eval_coord(c, 2, grid_at(k.grid2, k.grid2_n[0], (int32)a[0].u), grid_at(k.grid2 + 2, k.grid2_n[1], (int32)a[1].u));
	return 0;
}

static uint32 on_EvalMesh1(Context *c, int, const Arg *a)
{
	const Kept &k = c->a.k;
	const uint32 mode = a[0].u;
	if (mode != GL_POINT && mode != GL_LINE) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	List list;
	for (int32 i = (int32)a[1].u; i <= (int32)a[2].u; i++)
		add(c, list, 1, grid_at(k.grid1, k.grid1_n, i), 0);
	draw(c, mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP, list);
	return 0;
}

static uint32 on_EvalMesh2(Context *c, int, const Arg *a)
{
	const Kept &k = c->a.k;
	const uint32 mode = a[0].u;
	const int32 i1 = (int32)a[1].u, i2 = (int32)a[2].u, j1 = (int32)a[3].u, j2 = (int32)a[4].u;
	if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	List list;
#define U(i) grid_at(k.grid2, k.grid2_n[0], i)
#define V(j) grid_at(k.grid2 + 2, k.grid2_n[1], j)
	if (mode == GL_POINT) {
		for (int32 j = j1; j <= j2; j++)
			for (int32 i = i1; i <= i2; i++)
				add(c, list, 2, U(i), V(j));
		draw(c, GL_POINTS, list);
	} else if (mode == GL_LINE) {
		for (int32 j = j1; j <= j2; j++) {
			for (int32 i = i1; i <= i2; i++)
				add(c, list, 2, U(i), V(j));
			draw(c, GL_LINE_STRIP, list);
		}
		for (int32 i = i1; i <= i2; i++) {
			for (int32 j = j1; j <= j2; j++)
				add(c, list, 2, U(i), V(j));
			draw(c, GL_LINE_STRIP, list);
		}
	} else
		for (int32 j = j1; j < j2; j++) {
			for (int32 i = i1; i <= i2; i++) {
				add(c, list, 2, U(i), V(j));
				add(c, list, 2, U(i), V(j + 1));
			}
			draw(c, GL_QUAD_STRIP, list);
		}
#undef U
#undef V
	return 0;
}

const CallEntry eval_calls[] = {
	{F_glMap1d, on_Map1},
	{F_glMap1f, on_Map1},
	{F_glMap2d, on_Map2},
	{F_glMap2f, on_Map2},
	{F_glGetMapdv, on_GetMap},
	{F_glGetMapfv, on_GetMap},
	{F_glGetMapiv, on_GetMap},
	{F_glMapGrid1d, on_MapGrid1},
	{F_glMapGrid1f, on_MapGrid1},
	{F_glMapGrid2d, on_MapGrid2},
	{F_glMapGrid2f, on_MapGrid2},
	{F_glEvalCoord1d, on_EvalCoord},
	{F_glEvalCoord1f, on_EvalCoord},
	{F_glEvalCoord1dv, on_EvalCoord},
	{F_glEvalCoord1fv, on_EvalCoord},
	{F_glEvalCoord2d, on_EvalCoord},
	{F_glEvalCoord2f, on_EvalCoord},
	{F_glEvalCoord2dv, on_EvalCoord},
	{F_glEvalCoord2fv, on_EvalCoord},
	{F_glEvalPoint1, on_EvalPoint},
	{F_glEvalPoint2, on_EvalPoint},
	{F_glEvalMesh1, on_EvalMesh1},
	{F_glEvalMesh2, on_EvalMesh2},
	{-1, NULL}
};

}	// namespace gl
