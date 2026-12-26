/*
 *  test_primitive.cpp - Tests of primitive assembly (gl_primitive.cpp)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Vertices in clip coordinates go in; the triangles the GPU would be given
 *  come out, and are checked against what OpenGL 1.1 says: how each mode
 *  puts vertices together, the viewport, clipping, culling, polygon mode
 *  and offset, flat shading, two-sided colours, fog and projective texture
 *  coordinates. Needs no emulator and no GPU: tests/opengl/run.sh builds
 *  and runs it.
 */

#include "../../SheepRazor/src/opengl/gl_primitive.h"
#include "../../SheepRazor/src/gpu/gpu_overlap.h"

#include <stdarg.h>
#include <stdio.h>

using namespace gl;

// The state machine's log: nothing here should need it
namespace gl {
void Note(const char *, ...) {}
void Missing(const char *what) { printf("FAIL  asked for: %s\n", what); }
}

static int checks = 0, failures = 0;

static void check(const char *what, bool ok)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	}
}

static bool near(float a, float b, float eps = 1e-4f)
{
	return fabsf(a - b) <= eps;
}

// A vertex at x, y, z (w 1) with a colour
static Vtx vtx(float x, float y, float z, float r = 1, float g = 1, float b = 1, float w = 1)
{
	Vtx v;
	v.c[0] = x * w; v.c[1] = y * w; v.c[2] = z * w; v.c[3] = w;
	v.col[0] = r; v.col[1] = g; v.col[2] = b; v.col[3] = 1;
	v.sec[0] = r / 2; v.sec[1] = g / 2; v.sec[2] = b / 2;
	v.stq[0] = v.stq[1] = 0; v.stq[2] = 1;
	v.st1[0] = v.st1[1] = 0; v.st1[2] = 1;
	v.ez = -z;
	v.r = 1;
	v.edge = true;
	return v;
}

static Attribs attribs()
{
	Attribs a;
	a.viewport[2] = 64;
	a.viewport[3] = 64;
	return a;
}

static Env plain()
{
	Env e;
	e.textured = e.kd_color = e.ks_color = e.alpha_one = e.fog = false;
	e.fog_rgb[0] = e.fog_rgb[1] = e.fog_rgb[2] = 0;
	e.nuser = 0;
	return e;
}

// Back colours for n vertices, as two-sided lighting gives them: here 1 -
// the front colour, and 1 - the secondary colour
static std::vector<VtxBack> backs(const Vtx *v, int n)
{
	std::vector<VtxBack> b(n);
	for (int i = 0; i < n; i++) {
		for (int k = 0; k < 3; k++) {
			b[i].col[k] = 1 - v[i].col[k];
			b[i].sec[k] = 1 - v[i].sec[k];
		}
		b[i].col[3] = 1;
	}
	return b;
}

static Assembly as;

// What a mode makes of n vertices, with their back colours where back is not NULL
static const std::vector<gpu::Vertex> &run(const Attribs &a, const Env &e, uint32 mode, const Vtx *v, int n,
	const VtxBack *back = NULL)
{
	as.out.clear();
	as.more.clear();
	as.height = 64;
	assemble(a, e, mode, v, n, as, false, back);
	return as.out;
}

static size_t count(const Attribs &a, uint32 mode, int n)
{
	// A fan of small counter-clockwise steps round the centre, all inside
	std::vector<Vtx> v;
	for (int i = 0; i < n; i++) {
		const float t = 6.2831853f * i / (n > 2 ? n : 3);
		v.push_back(vtx(0.5f * cosf(t), 0.5f * sinf(t), 0));
	}
	return run(a, plain(), mode, v.data(), n).size();
}

static void modes()
{
	const Attribs a = attribs();
	check("points: a square of two triangles each", count(a, GL_POINTS, 3) == 18);
	check("lines: pairs", count(a, GL_LINES, 5) == 12);
	check("line strip: n - 1 segments", count(a, GL_LINE_STRIP, 5) == 24);
	check("line loop: n segments", count(a, GL_LINE_LOOP, 5) == 30);
	check("line loop of two: one segment", count(a, GL_LINE_LOOP, 2) == 6);
	check("triangles: threes, the rest dropped", count(a, GL_TRIANGLES, 8) == 6);
	check("triangle fan: n - 2", count(a, GL_TRIANGLE_FAN, 6) == 12);
	check("quads: fours, two triangles each", count(a, GL_QUADS, 9) == 12);
	check("polygon: n - 2 triangles", count(a, GL_POLYGON, 7) == 15);
	check("polygon of two: nothing", count(a, GL_POLYGON, 2) == 0);
	check("no vertices: nothing", count(a, GL_TRIANGLES, 0) == 0);

	// A strip and a quad strip keep every triangle's winding
	Vtx s[6];
	for (int i = 0; i < 6; i++)
		s[i] = vtx(-0.8f + 0.3f * (i / 2), (i & 1) ? -0.5f : 0.5f, 0);		// Top, bottom, top, bottom...
	Attribs cull = a;
	cull.cull = true;
	cull.cull_mode = GL_BACK;
	check("triangle strip: n - 2, all facing one way", run(cull, plain(), GL_TRIANGLE_STRIP, s, 6).size() == 12);
	check("quad strip: (n - 2) / 2 quads, all facing one way", run(cull, plain(), GL_QUAD_STRIP, s, 6).size() == 12);
	cull.cull_mode = GL_FRONT;
	check("...and none facing the other", run(cull, plain(), GL_TRIANGLE_STRIP, s, 6).empty()
		&& run(cull, plain(), GL_QUAD_STRIP, s, 6).empty());
}

static void viewport()
{
	Attribs a = attribs();
	const Vtx t[3] = {vtx(-1, -1, 0), vtx(1, -1, 0), vtx(0, 1, 1)};
	const std::vector<gpu::Vertex> &o = run(a, plain(), GL_TRIANGLES, t, 3);
	check("a triangle: three vertices", o.size() == 3);
	if (o.size() != 3)
		return;
	// OpenGL's window has y up; the target's pixels have y down
	check("bottom left is x 0, y 64", near(o[0].x, 0) && near(o[0].y, 64));
	check("bottom right is x 64, y 64", near(o[1].x, 64) && near(o[1].y, 64));
	check("top middle is x 32, y 0", near(o[2].x, 32) && near(o[2].y, 0));
	check("depth: z 0 is 0.5, z 1 is 1", near(o[0].z, 0.5f) && near(o[2].z, 1));
	check("the colour goes through", o[0].r == 1 && o[0].g == 1 && o[0].b == 1 && o[0].a == 1);
	check("untextured: the texture scale is 1, the highlight 0", o[0].kr == 1 && o[0].sr == 0);

	a.viewport[0] = 16; a.viewport[1] = 8; a.viewport[2] = 32; a.viewport[3] = 16;
	a.depth_near = 0.25; a.depth_far = 0.75;
	const std::vector<gpu::Vertex> &p = run(a, plain(), GL_TRIANGLES, t, 3);
	check("a viewport of its own: x", near(p[0].x, 16) && near(p[1].x, 48) && near(p[2].x, 32));
	check("...y", near(p[0].y, 64 - 8) && near(p[2].y, 64 - 24));
	check("glDepthRange: z 0 is 0.5, z 1 is 0.75", near(p[0].z, 0.5f) && near(p[2].z, 0.75f));
}

static void clipping()
{
	const Attribs a = attribs();
	// Two corners in front of the near plane (z < -w): a quad is left
	const Vtx t[3] = {vtx(-0.5f, -0.5f, 0), vtx(0.5f, -0.5f, 0), vtx(0, 0.5f, -2)};
	const std::vector<gpu::Vertex> &o = run(a, plain(), GL_TRIANGLES, t, 3);
	check("near plane: the triangle becomes a quad", o.size() == 6);
	bool inside = true;
	for (size_t i = 0; i < o.size(); i++)
		inside = inside && o[i].z >= -1e-5f && o[i].z <= 1;
	check("...with every depth in range", inside);

	const Vtx out[3] = {vtx(-0.5f, -0.5f, 2), vtx(0.5f, -0.5f, 3), vtx(0, 0.5f, 2)};
	check("beyond the far plane: nothing", run(a, plain(), GL_TRIANGLES, out, 3).empty());
	const Vtx behind[3] = {vtx(-0.5f, -0.5f, 0, 1, 1, 1, -1), vtx(0.5f, -0.5f, 0, 1, 1, 1, -1), vtx(0, 0.5f, 0, 1, 1, 1, -1)};
	check("behind the eye (w < 0): nothing", run(a, plain(), GL_TRIANGLES, behind, 3).empty());
	check("a point outside: nothing", run(a, plain(), GL_POINTS, out, 1).empty());

	const Vtx l[2] = {vtx(0, 0, 0), vtx(0, 0, 3)};
	const std::vector<gpu::Vertex> &lo = run(a, plain(), GL_LINES, l, 2);
	bool cut = lo.size() == 6;
	for (size_t i = 0; i < lo.size(); i++)
		cut = cut && lo[i].z <= 1 + 1e-5f;
	check("a line through the far plane is cut there", cut);

	// A user plane x >= 0 in clip coordinates: the right half is left
	Env e = plain();
	e.nuser = 1;
	e.user[0][0] = 1; e.user[0][1] = e.user[0][2] = e.user[0][3] = 0;
	const Vtx q[4] = {vtx(-0.5f, -0.5f, 0), vtx(0.5f, -0.5f, 0), vtx(0.5f, 0.5f, 0), vtx(-0.5f, 0.5f, 0)};
	const std::vector<gpu::Vertex> &u = run(a, e, GL_QUADS, q, 4);
	bool right = u.size() == 6;
	for (size_t i = 0; i < u.size(); i++)
		right = right && u[i].x >= 32 - 1e-3f && u[i].x <= 48 + 1e-3f;
	check("a user clip plane keeps its side", right);

	// user_planes: an eye-space plane under a projection that scales x by 2
	Attribs ua = attribs();
	ua.clip_on[2] = true;
	ua.clip_plane[2][0] = 1; ua.clip_plane[2][3] = -1;		// x_eye >= 1
	Matrix proj = IDENTITY;
	proj.m[0] = 2;
	Env ue = plain();
	user_planes(ua, proj, ue);
	check("user_planes: the enabled plane, in clip coordinates",
		ue.nuser == 1 && near(ue.user[0][0], 0.5f) && near(ue.user[0][3], -1));
	proj.m[0] = 0;
	user_planes(ua, proj, ue);
	check("user_planes: a singular projection clips nothing", ue.nuser == 0);
}

static void faces()
{
	Attribs a = attribs();
	const Vtx ccw[3] = {vtx(-0.5f, -0.5f, 0, 1, 0, 0), vtx(0.5f, -0.5f, 0, 0, 1, 0), vtx(0, 0.5f, 0, 0, 0, 1)};
	const Vtx cw[3] = {ccw[0], ccw[2], ccw[1]};
	a.cull = true;
	check("cull back: counter-clockwise is drawn", run(a, plain(), GL_TRIANGLES, ccw, 3).size() == 3);
	check("cull back: clockwise is not", run(a, plain(), GL_TRIANGLES, cw, 3).empty());
	a.front_face = GL_CW;
	check("glFrontFace(GL_CW) turns that round", run(a, plain(), GL_TRIANGLES, ccw, 3).empty()
		&& run(a, plain(), GL_TRIANGLES, cw, 3).size() == 3);
	a.front_face = GL_CCW;
	a.cull_mode = GL_FRONT_AND_BACK;
	check("cull both: nothing", run(a, plain(), GL_TRIANGLES, ccw, 3).empty() && run(a, plain(), GL_TRIANGLES, cw, 3).empty());
	a.cull = false;

	// A back face takes the back colours, where there are some (backs()
	// makes them 1 - front), and else the front ones
	const std::vector<VtxBack> ccwb = backs(ccw, 3), cwb = backs(cw, 3);
	const std::vector<gpu::Vertex> &f = run(a, plain(), GL_TRIANGLES, ccw, 3, ccwb.data());
	check("front face: the front colour", f[0].r == 1 && f[0].g == 0);
	const std::vector<gpu::Vertex> &b = run(a, plain(), GL_TRIANGLES, cw, 3, cwb.data());
	check("back face: the back colour", b.size() == 3 && b[0].r == 0 && b[0].g == 1 && b[1].b == 0 && b[2].g == 0);
	const std::vector<gpu::Vertex> &bf = run(a, plain(), GL_TRIANGLES, cw, 3);
	check("back face without back colours: the front colour", bf[0].r == 1 && bf[0].g == 0 && bf[1].b == 1);
	{
		// The secondary colour goes the same way
		Env e = plain();
		e.more = e.sum = true;
		run(a, e, GL_TRIANGLES, cw, 3, cwb.data());
		check("back face: the back secondary colour", as.more.size() == 3 && near(as.more[0].sum_r, 0.5f)
			&& near(as.more[1].sum_b, 0.5f) && near(as.more[0].sum_g, 1));
		run(a, e, GL_TRIANGLES, ccw, 3, ccwb.data());
		check("front face: the front secondary colour", as.more.size() == 3 && near(as.more[0].sum_r, 0.5f)
			&& near(as.more[0].sum_g, 0));
	}
	{
		// Clipped by the far plane, a back face takes the back colours
		// clipped as the front ones would have been
		const Vtx deep[3] = {vtx(-0.5f, -0.5f, 0, 1, 0, 0), vtx(0, 0.5f, 3, 0, 0, 1), vtx(0.5f, -0.5f, 0, 0, 1, 0)};
		const std::vector<VtxBack> deepb = backs(deep, 3);
		const std::vector<gpu::Vertex> front = run(a, plain(), GL_TRIANGLES, deep, 3);
		const std::vector<gpu::Vertex> &back = run(a, plain(), GL_TRIANGLES, deep, 3, deepb.data());
		bool same = front.size() == 6 && back.size() == front.size();
		for (size_t i = 0; same && i < front.size(); i++)
			same = front[i].x == back[i].x && front[i].y == back[i].y && front[i].z == back[i].z
				&& near(back[i].r, 1 - front[i].r) && near(back[i].g, 1 - front[i].g)
				&& near(back[i].b, 1 - front[i].b);
		check("clipped back face: the back colours, clipped", same);
	}

	a.shade_model = GL_FLAT;
	const std::vector<gpu::Vertex> &fl = run(a, plain(), GL_TRIANGLES, ccw, 3);
	check("flat: every corner has the last vertex's colour",
		fl[0].b == 1 && fl[1].b == 1 && fl[2].b == 1 && fl[0].r == 0 && fl[1].g == 0);
	const std::vector<gpu::Vertex> &flb = run(a, plain(), GL_TRIANGLES, cw, 3, cwb.data());
	check("flat back face: the last vertex's back colour",
		flb[0].r == 1 && flb[0].g == 0 && flb[0].b == 1 && flb[1].g == 0 && flb[2].g == 0);
	const std::vector<gpu::Vertex> &ll = run(a, plain(), GL_LINES, ccw, 2);
	check("flat line: the second vertex's colour", ll.size() == 6 && ll[0].g == 1 && ll[0].r == 0);
	a.shade_model = GL_SMOOTH;

	a.polygon_mode[0] = GL_LINE;
	check("polygon mode line: an edge each", run(a, plain(), GL_TRIANGLES, ccw, 3).size() == 18);
	Vtx inner[3] = {ccw[0], ccw[1], ccw[2]};
	inner[1].edge = false;
	check("polygon mode line: no line for an edge that glEdgeFlag turned off", run(a, plain(), GL_TRIANGLES, inner, 3).size() == 12);
	check("...but in a strip every edge is drawn", run(a, plain(), GL_TRIANGLE_STRIP, inner, 3).size() == 18);
	a.polygon_mode[0] = GL_POINT;
	check("polygon mode point: a point each", run(a, plain(), GL_TRIANGLES, ccw, 3).size() == 18);
	check("...for front faces only", run(a, plain(), GL_TRIANGLES, cw, 3).size() == 3);
	a.polygon_mode[0] = GL_FILL;

	// Polygon offset: units of the smallest depth step, and the slope
	a.offset_fill = true;
	a.offset_units = 4;
	const std::vector<gpu::Vertex> &o = run(a, plain(), GL_TRIANGLES, ccw, 3);
	check("polygon offset: 4 units on a flat triangle", near(o[0].z, 0.5f + 4.0f / (1 << 23), 1e-7f));
	const Vtx slope[3] = {vtx(-1, -1, 0), vtx(1, -1, 1), vtx(-1, 1, 0)};		// Depth rises 0.5 over 64 pixels of x
	a.offset_units = 0;
	a.offset_factor = 2;
	const std::vector<gpu::Vertex> &sl = run(a, plain(), GL_TRIANGLES, slope, 3);
	check("polygon offset: factor times the depth slope", near(sl[0].z, 0.5f + 2 * 0.5f / 64, 1e-6f));
	a.offset_fill = false;
	check("...only while enabled", near(run(a, plain(), GL_TRIANGLES, slope, 3)[0].z, 0.5f, 1e-7f));

	// Points and lines are as wide as their sizes
	a.point_size = 4;
	const Vtx p = vtx(0, 0, 0);
	const std::vector<gpu::Vertex> &pt = run(a, plain(), GL_POINTS, &p, 1);
	check("a point of size 4 is 4 pixels square", near(pt[0].x, 30) && near(pt[1].x, 34) && near(pt[0].y, 34) && near(pt[2].y, 30));
	a.line_width = 6;
	const Vtx h[2] = {vtx(-0.5f, 0, 0), vtx(0.5f, 0, 0)};
	const std::vector<gpu::Vertex> &ln = run(a, plain(), GL_LINES, h, 2);
	check("a line of width 6 is 6 pixels across", near(fabsf(ln[0].y - ln[1].y), 6));
}

static void fog()
{
	Attribs a = attribs();
	a.fog_mode = GL_LINEAR;
	a.fog_start = 1; a.fog_end = 3;
	check("linear fog: 1 at the start", near(fog_factor(a, -1), 1));
	check("linear fog: half way", near(fog_factor(a, -2), 0.5f));
	check("linear fog: 0 at the end and beyond", fog_factor(a, -3) == 0 && fog_factor(a, -9) == 0);
	check("linear fog: the distance is |z|", near(fog_factor(a, 2), 0.5f));
	a.fog_start = a.fog_end = 2;
	check("linear fog, start == end: 1 up to it, then 0", fog_factor(a, -2) == 1 && fog_factor(a, -2.5f) == 0);
	a.fog_mode = GL_EXP;
	a.fog_density = 0.5f;
	check("exp fog", near(fog_factor(a, -2), expf(-1)));
	a.fog_mode = GL_EXP2;
	check("exp2 fog", near(fog_factor(a, -4), expf(-4)));
	a.fog_density = NAN;
	check("a NaN gives 0", fog_factor(a, -1) == 0);

	// Untextured, the colour itself is mixed with the fog colour
	a = attribs();
	a.fog = true;
	a.fog_mode = GL_LINEAR;
	a.fog_start = 0; a.fog_end = 2;
	Env e = plain();
	e.fog = true;
	e.fog_rgb[0] = 0; e.fog_rgb[1] = 0; e.fog_rgb[2] = 1;
	Vtx t[3] = {vtx(-0.5f, -0.5f, 0, 1, 0, 0), vtx(0.5f, -0.5f, 0, 1, 0, 0), vtx(0, 0.5f, 0, 1, 0, 0)};
	for (int i = 0; i < 3; i++)
		t[i].ez = -1;		// Half way
	const std::vector<gpu::Vertex> &o = run(a, e, GL_TRIANGLES, t, 3);
	check("fog, untextured: half the colour, half the fog", near(o[0].r, 0.5f) && near(o[0].b, 0.5f));
	// Textured, the scale takes the factor and the highlight the fog colour
	e.textured = e.kd_color = true;
	const std::vector<gpu::Vertex> &x = run(a, e, GL_TRIANGLES, t, 3);
	check("fog, textured: the scale and the highlight carry it",
		near(x[0].kr, 0.5f) && near(x[0].sb, 0.5f) && x[0].r == 1 && x[0].b == 0);
}

static void texcoords()
{
	const Attribs a = attribs();
	Env e = plain();
	e.textured = true;
	Vtx t[3] = {vtx(-0.5f, -0.5f, 0), vtx(0.5f, -0.5f, 0), vtx(0, 0.5f, 0)};
	t[1].stq[0] = 1;
	t[2].stq[1] = 1;
	const std::vector<gpu::Vertex> &o = run(a, e, GL_TRIANGLES, t, 3);
	check("q of 1: s and t as they are, 1/w untouched", o[1].u == 1 && o[2].v == 1 && o[0].inv_w == 1 && o[0].rq == 0);

	// q of 2 everywhere scales to 1: s and t halve
	for (int i = 0; i < 3; i++)
		t[i].stq[2] = 2;
	const std::vector<gpu::Vertex> &h = run(a, e, GL_TRIANGLES, t, 3);
	check("an even q is divided out", near(h[1].u, 0.5f) && near(h[2].v, 0.5f) && near(h[0].inv_w, 1) && near(h[0].rq, 1));

	// q varies: it goes into 1/w, and rq undoes it for the colours
	t[0].stq[2] = 1; t[1].stq[2] = 2; t[2].stq[2] = 4;
	const std::vector<gpu::Vertex> &p = run(a, e, GL_TRIANGLES, t, 3);
	check("a varying q goes into 1/w", near(p[0].inv_w, 0.25f) && near(p[1].inv_w, 0.5f) && near(p[2].inv_w, 1));
	check("...with 1/q beside it", near(p[0].rq, 4) && near(p[1].rq, 2) && near(p[2].rq, 1));
	check("...and s and t scaled to the largest", near(p[1].u, 0.25f) && near(p[2].v, 0.25f));

	// Untextured, or q of both signs: divided at the vertices
	t[0].stq[2] = -1;
	const std::vector<gpu::Vertex> &m = run(a, e, GL_TRIANGLES, t, 3);
	check("q of both signs: divided at the vertices", m[0].inv_w == 1 && near(m[1].u, 0.5f) && m[0].rq == 0);

	// Unit 1 is not folded: s/w, t/w, q/w
	t[0].stq[2] = t[1].stq[2] = t[2].stq[2] = 1;
	t[1].st1[0] = 3; t[1].st1[2] = 2;
	const std::vector<gpu::Vertex> &u = run(a, e, GL_TRIANGLES, t, 3);
	check("unit 1: s and q as given", u[1].u1 == 3 && u[1].g1 == 2);

	// The environment decides what the colour does to the texture
	Vtx c[3] = {vtx(-0.5f, -0.5f, 0, 0.5f, 0.25f, 0), vtx(0.5f, -0.5f, 0, 0.5f, 0.25f, 0), vtx(0, 0.5f, 0, 0.5f, 0.25f, 0)};
	c[0].col[3] = 0.5f;
	e.kd_color = true;
	check("modulate: the scale is the colour", run(a, e, GL_TRIANGLES, c, 3)[0].kr == 0.5f);
	e.kd_color = false;
	e.ks_color = true;
	check("add: the highlight is the colour", run(a, e, GL_TRIANGLES, c, 3)[0].sg == 0.25f && run(a, e, GL_TRIANGLES, c, 3)[0].kr == 1);
	e.ks_color = false;
	e.alpha_one = true;
	check("replace with a texture's alpha: the vertex alpha is 1", run(a, e, GL_TRIANGLES, c, 3)[0].a == 1);
	e.alpha_one = false;
	check("...otherwise the vertex's", run(a, e, GL_TRIANGLES, c, 3)[0].a == 0.5f);
}

// gpu_overlap.h: which triangles a logic op's draw may take from one copy of the target
static void overlap()
{
	auto tri = [](float x0, float y0, float x1, float y1, float x2, float y2, gpu::Vertex *v) {
		v[0].x = x0; v[0].y = y0; v[1].x = x1; v[1].y = y1; v[2].x = x2; v[2].y = y2;
	};
	gpu::Vertex a[3], b[3];
	tri(0, 0, 10, 0, 10, 10, a);
	tri(0, 0, 10, 10, 0, 10, b);
	check("overlap: the two halves of a quad share an edge, not area", !gpu::triangles_overlap(a, b));
	check("overlap: a triangle lies over itself", gpu::triangles_overlap(a, a));
	tri(5, 1, 9, 1, 9, 4, b);
	check("overlap: one inside the other", gpu::triangles_overlap(a, b) && gpu::triangles_overlap(b, a));
	tri(10, 10, 20, 10, 20, 20, b);
	check("overlap: touching at a corner is not", !gpu::triangles_overlap(a, b));
	tri(-5, 5, 15, 5, 5, 6, b);
	check("overlap: crossing, with no corner inside the other", gpu::triangles_overlap(a, b));
	tri(0, 5, 4, 9, 0, 9, b);
	check("overlap: apart along a slanted edge only", !gpu::triangles_overlap(a, b));
	const gpu::Box x = gpu::triangle_box(a);
	check("overlap: a triangle's box holds its pixels", x.x0 <= 0 && x.y0 <= 0 && x.x1 >= 10 && x.y1 >= 10);
	tri(30, 30, 40, 30, 40, 40, b);
	check("overlap: boxes apart", !gpu::boxes_overlap(x, gpu::triangle_box(b)) && gpu::boxes_overlap(x, x));
}

int main()
{
	overlap();
	modes();
	viewport();
	clipping();
	faces();
	fog();
	texcoords();
	printf("primitive: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
