/*
 *  test_math.cpp - Tests of the OpenGL state machine's matrices (gl_math.h)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Needs no emulator and no GPU: tests/opengl/run.sh builds and runs it.
 */

#include "../../SheepRazor/src/opengl/gl_math.h"

#include <stdio.h>

using namespace gl;

static int checks = 0, failures = 0;

static void check(const char *what, bool ok)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	}
}

static bool near(const Matrix &a, const Matrix &b, float eps)
{
	for (int i = 0; i < 16; i++)
		if (!(fabsf(a.m[i] - b.m[i]) <= eps))
			return false;
	return true;
}

int main()
{
	// Column-major: m[12..14] is the translation
	Matrix t = IDENTITY;
	t.m[12] = 2; t.m[13] = 3; t.m[14] = 4;
	Matrix s = IDENTITY;
	s.m[0] = 2; s.m[5] = 4; s.m[10] = 8;

	const float p[4] = {1, 1, 1, 1};
	float r[4];
	transform(t, p, r);
	check("translate a point", r[0] == 3 && r[1] == 4 && r[2] == 5 && r[3] == 1);
	const float d[4] = {1, 1, 1, 0};
	transform(t, d, r);
	check("a direction is not translated", r[0] == 1 && r[1] == 1 && r[2] == 1 && r[3] == 0);

	// mul(a, b) applies b first, as glMultMatrix does to the current matrix
	transform(mul(t, s), p, r);
	check("mul(t, s): scaled, then moved", r[0] == 4 && r[1] == 7 && r[2] == 12);
	transform(mul(s, t), p, r);
	check("mul(s, t): moved, then scaled", r[0] == 6 && r[1] == 16 && r[2] == 40);

	check("identity is the identity", is_identity(IDENTITY));
	check("a translation is not", !is_identity(t));
	check("mul by the identity changes nothing", near(mul(t, IDENTITY), t, 0) && near(mul(IDENTITY, t), t, 0));

	// Inverses
	Matrix inv;
	check("the identity inverts", invert(IDENTITY, inv) && near(inv, IDENTITY, 0));
	check("a translation inverts", invert(t, inv) && inv.m[12] == -2 && inv.m[13] == -3 && inv.m[14] == -4);
	check("a scale inverts", invert(s, inv) && inv.m[0] == 0.5f && inv.m[5] == 0.25f && inv.m[10] == 0.125f);

	// A projection with a rotation in front of it: a general matrix
	Matrix g = {{0.9f, 0.1f, -0.3f, 0, -0.2f, 1.4f, 0.2f, 0, 0.3f, -0.1f, -1.2f, -1, 0.5f, 2, -0.4f, 0}};
	check("a general matrix inverts", invert(g, inv));
	check("...and a times its inverse is the identity", near(mul(g, inv), IDENTITY, 1e-5f));
	check("...either way round", near(mul(inv, g), IDENTITY, 1e-5f));

	Matrix z = IDENTITY;
	z.m[10] = 0;		// Flattens z: singular
	check("a singular matrix does not invert", !invert(z, inv));
	Matrix nan = IDENTITY;
	nan.m[0] = NAN;
	check("nor one with a NaN", !invert(nan, inv));

	// What the transformation calls multiply by
	const float o[4] = {0, 0, 0, 1}, x1[4] = {1, 0, 0, 1};
	transform(translation(2, 3, 4), o, r);
	check("translation moves the origin", r[0] == 2 && r[1] == 3 && r[2] == 4 && r[3] == 1);
	transform(scaling(2, 3, 4), p, r);
	check("scaling scales each axis", r[0] == 2 && r[1] == 3 && r[2] == 4);
	Matrix rot;
	check("rotation about z", rotation(90, 0, 0, 1, rot));
	transform(rot, x1, r);
	check("...a quarter turn takes x to y", fabsf(r[0]) < 1e-6f && fabsf(r[1] - 1) < 1e-6f && r[2] == 0);
	check("rotation: the axis need not be a unit vector", rotation(90, 0, 0, 5, inv) && near(inv, rot, 1e-6f));
	check("rotation about x takes y to z", rotation(90, 1, 0, 0, rot) && fabsf(rot.m[6] - 1) < 1e-6f && fabsf(rot.m[9] + 1) < 1e-6f);
	// As Apple's OpenGL 1.2.4 was measured
	Matrix about_x;
	rotation(90, 1, 0, 0, about_x);
	check("rotation about no axis is about x", rotation(90, 0, 0, 0, rot) && near(rot, about_x, 0));
	check("rotation: the cosine of a quarter turn is single precision's", about_x.m[5] == -4.37113883e-08f);
	check("a rotation's inverse is the turn back", rotation(30, 1, 2, 3, rot) && rotation(-30, 1, 2, 3, inv) && near(mul(rot, inv), IDENTITY, 1e-6f));

	// glOrtho maps the box to the cube from -1 to 1; z is turned over
	const Matrix orth = ortho(0, 640, 0, 480, -1, 1);
	const float corner[4] = {640, 480, -1, 1};
	transform(orth, corner, r);
	check("ortho: the far top right corner", fabsf(r[0] - 1) < 1e-6f && fabsf(r[1] - 1) < 1e-6f && fabsf(r[2] - 1) < 1e-6f && r[3] == 1);
	transform(orth, o, r);
	check("ortho: the origin is the bottom left, half way in depth", r[0] == -1 && r[1] == -1 && fabsf(r[2]) < 1e-6f);

	// glFrustum: the near plane's corner goes to (1, 1, -1) after the divide, the far plane to z 1
	const Matrix fr = frustum(-1, 1, -1, 1, 1, 3);
	const float nc[4] = {1, 1, -1, 1}, fc[4] = {0, 0, -3, 1};
	transform(fr, nc, r);
	check("frustum: the near corner", fabsf(r[0] / r[3] - 1) < 1e-6f && fabsf(r[1] / r[3] - 1) < 1e-6f && fabsf(r[2] / r[3] + 1) < 1e-6f && r[3] == 1);
	transform(fr, fc, r);
	check("frustum: the far plane", fabsf(r[2] / r[3] - 1) < 1e-6f && r[3] == 3);

	check("clamp01 below", clamp01(-0.5f) == 0);
	check("clamp01 above", clamp01(1.5f) == 1);
	check("clamp01 inside", clamp01(0.25f) == 0.25f);

	printf("math: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
