/*
 *  test_texgen.cpp - gl_texgen.h against the equations of OpenGL 1.1, section 2.10
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  Random affine modelview matrices, planes and normals, and the sphere map
 *  at points whose values are known. Exit status 0 when all checks pass.
 */

#include "../../SheepRazor/src/opengl/gl_texgen.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

namespace {

int failures = 0;

void check(bool ok, const char *what, int i)
{
	if (!ok) {
		failures++;
		if (failures < 20)
			printf("FAIL %s (case %d)\n", what, i);
	}
}

// From -1 to 1. A generator of our own: the cases are then the same on
// every host, which rand()'s are not (with Windows' rand(), one of the
// 2000 matrices was too close to singular for the tolerance below).
double frand()
{
	static uint32_t state = 1;
	state = state * 1664525u + 1013904223u;
	return (state >> 8) / (double)0xffffff * 2 - 1;
}

// A column-major affine matrix with a random rotation-ish linear part and translation
void random_affine(float *m)
{
	for (int i = 0; i < 12; i++)
		m[i] = (float)(frand() * 2);
	m[3] = m[7] = m[11] = 0;
	m[12] = (float)(frand() * 5);
	m[13] = (float)(frand() * 5);
	m[14] = (float)(frand() * 5);
	m[15] = 1;
}

// out = a * b, column-major
void mul(const float *a, const float *b, float *out)
{
	for (int c = 0; c < 4; c++)
		for (int r = 0; r < 4; r++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += a[k * 4 + r] * b[c * 4 + k];
			out[c * 4 + r] = s;
		}
}

void apply(const float *m, const float *v, float *out)
{
	for (int r = 0; r < 4; r++)
		out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}

bool near(double a, double b, double tol)
{
	return fabs(a - b) <= tol * (1 + fabs(b));
}

}	// namespace

int main()
{
	const int cases = 2000;

	// The inverse: M times its inverse is the identity
	for (int i = 0; i < cases; i++) {
		float m[16], inv[16], p[16];
		random_affine(m);
		if (!gl_texgen::invert(m, inv)) {
			check(false, "a random affine matrix is singular", i);
			continue;
		}
		mul(m, inv, p);
		bool ok = true;
		for (int c = 0; c < 4; c++)
			for (int r = 0; r < 4; r++)
				ok = ok && near(p[c * 4 + r], c == r, 1e-3);
		check(ok, "inverse", i);
	}
	{
		const float zero[16] = {0};
		float out[16] = {0};
		check(!gl_texgen::invert(zero, out), "the zero matrix has no inverse", 0);
		float sing[16] = {1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1};	// Two equal columns
		check(!gl_texgen::invert(sing, out), "two equal columns have no inverse", 1);
	}

	// Object linear: the plane at the object position
	{
		const float plane[4] = {0.5f, -1, 2, 3}, pos[4] = {1, 2, 3, 1};
		check(near(gl_texgen::plane(plane, pos), 0.5 - 2 + 6 + 3, 1e-6), "plane equation", 0);
	}

	// Eye linear: the plane is taken through the inverse of the modelview at the
	// time of the call, so at that modelview it is the object plane again
	for (int i = 0; i < cases; i++) {
		float mcall[16], inv[16], pw[4], pe[4], pos[4], eye[4];
		random_affine(mcall);
		for (int k = 0; k < 4; k++) {
			pw[k] = (float)frand();
			pos[k] = (float)frand();
		}
		pos[3] = 1;
		if (!gl_texgen::invert(mcall, inv)) {
			check(false, "modelview inverse", i);
			continue;
		}
		gl_texgen::through_inverse(inv, pw, pe);
		apply(mcall, pos, eye);
		check(near(gl_texgen::plane(pe, eye), gl_texgen::plane(pw, pos), 1e-3), "eye plane at the call's modelview", i);
	}
	{
		// A translation of 1 along x: the object plane x is the eye plane x - 1
		const float t[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1};
		float inv[16], pw[4] = {1, 0, 0, 0}, pe[4];
		gl_texgen::invert(t, inv);
		gl_texgen::through_inverse(inv, pw, pe);
		check(near(pe[0], 1, 1e-6) && near(pe[1], 0, 1e-6) && near(pe[2], 0, 1e-6) && near(pe[3], -1, 1e-6),
			"eye plane through a translation", 0);
	}

	// Eye normal: the inverse transpose. A tangent of the surface stays perpendicular
	// to the normal under the same transformation.
	for (int i = 0; i < cases; i++) {
		float m[16], n[3], r[3], t[3], nn[3];
		random_affine(m);
		for (int k = 0; k < 3; k++) {
			n[k] = (float)frand();
			r[k] = (float)frand();
		}
		// t = n x r, perpendicular to n
		t[0] = n[1] * r[2] - n[2] * r[1];
		t[1] = n[2] * r[0] - n[0] * r[2];
		t[2] = n[0] * r[1] - n[1] * r[0];
		float tt[4] = {t[0], t[1], t[2], 0}, tv[4];
		apply(m, tt, tv);	// Tangent as a direction: no translation
		gl_texgen::eye_normal(m, n, nn);
		const double dot = tv[0] * nn[0] + tv[1] * nn[1] + tv[2] * nn[2];
		double len = sqrt(tv[0] * tv[0] + tv[1] * tv[1] + tv[2] * tv[2]);
		check(len < 1e-6 || fabs(dot) < 1e-3 * len + 1e-4, "eye normal stays perpendicular", i);
		double nl = sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
		check(near(nl, 1, 1e-4), "eye normal is unit length", i);
	}
	{
		// Scale by 2 along x: the normal (1, 1, 0)/sqrt2 becomes (1/2, 1, 0) up to length
		const float s[16] = {2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
		const float n[3] = {(float)(1 / sqrt(2.0)), (float)(1 / sqrt(2.0)), 0};
		float out[3];
		gl_texgen::eye_normal(s, n, out);
		const double l = sqrt(0.25 + 1);
		check(near(out[0], 0.5 / l, 1e-5) && near(out[1], 1 / l, 1e-5) && near(out[2], 0, 1e-6), "eye normal under a scale", 0);
	}

	// Sphere map: known points
	{
		float s, t;
		const float n[3] = {0, 0, 1};
		const float e1[3] = {0, 0, -1};	// Looking back at the normal: the reflection points at the viewer
		gl_texgen::sphere_map(e1, n, s, t);
		check(near(s, 0.5, 1e-6) && near(t, 0.5, 1e-6), "sphere map of a head-on view", 0);
		const float e2[3] = {1, 0, 0};	// Grazing: reflection is (1, 0, 0), m = 2 sqrt2
		gl_texgen::sphere_map(e2, n, s, t);
		check(near(s, 1 / (2 * sqrt(2.0)) + 0.5, 1e-6) && near(t, 0.5, 1e-6), "sphere map of a grazing view", 1);
		const float e3[3] = {0, -1, 0};
		gl_texgen::sphere_map(e3, n, s, t);
		check(near(s, 0.5, 1e-6) && near(t, 0.5 - 1 / (2 * sqrt(2.0)), 1e-6), "sphere map t sign", 2);
	}

	if (failures)
		printf("%d checks failed\n", failures);
	else
		printf("texgen: all checks pass\n");
	return failures ? 1 : 0;
}
