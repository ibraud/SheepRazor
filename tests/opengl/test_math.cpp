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

	check("clamp01 below", clamp01(-0.5f) == 0);
	check("clamp01 above", clamp01(1.5f) == 1);
	check("clamp01 inside", clamp01(0.25f) == 0.25f);

	printf("math: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
