/*
 *  gl_texgen.h - The arithmetic of glTexGen's modes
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
 *  Header only, with no state and no guest memory, so that tests/opengl can
 *  check it against the equations of OpenGL 1.1, section 2.10. Matrices are
 *  column-major as OpenGL keeps them: element (row r, column c) is m[c * 4 + r].
 */

#ifndef GL_TEXGEN_H
#define GL_TEXGEN_H

#include <math.h>
#include <string.h>

namespace gl_texgen {

// The inverse of a 4 x 4 matrix, by Gauss-Jordan elimination with partial
// pivoting. False, and out left alone, if the matrix is singular.
inline bool invert(const float *m, float *out)
{
	double a[4][8];
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++) {
			a[r][c] = m[c * 4 + r];
			a[r][4 + c] = r == c ? 1 : 0;
		}
	for (int col = 0; col < 4; col++) {
		int p = col;
		for (int r = col + 1; r < 4; r++)
			if (fabs(a[r][col]) > fabs(a[p][col]))
				p = r;
		if (!(fabs(a[p][col]) > 1e-300))
			return false;
		if (p != col)
			for (int c = 0; c < 8; c++) {
				const double t = a[p][c];
				a[p][c] = a[col][c];
				a[col][c] = t;
			}
		const double d = a[col][col];
		for (int c = 0; c < 8; c++)
			a[col][c] /= d;
		for (int r = 0; r < 4; r++)
			if (r != col && a[r][col] != 0) {
				const double f = a[r][col];
				for (int c = 0; c < 8; c++)
					a[r][c] -= f * a[col][c];
			}
	}
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			out[c * 4 + r] = (float)a[r][4 + c];
	return true;
}

// A plane equation p, taken as a row vector and multiplied by the inverse
// of m (the transformation the spec gives an eye plane when it is
// specified): out_j = sum_i p_i * inverse(m)(i, j). minv is that inverse.
inline void through_inverse(const float *minv, const float *p, float *out)
{
	for (int j = 0; j < 4; j++)
		out[j] = p[0] * minv[j * 4] + p[1] * minv[j * 4 + 1] + p[2] * minv[j * 4 + 2] + p[3] * minv[j * 4 + 3];
}

// The plane equation at v: p . v
inline float plane(const float *p, const float *v)
{
	return p[0] * v[0] + p[1] * v[1] + p[2] * v[2] + p[3] * v[3];
}

// The normal n of an object transformed to eye coordinates by the modelview
// matrix mv: the inverse transpose of its upper-left 3 x 3, times n, made
// unit length. For a 3 x 3 matrix A with columns a0, a1, a2, the inverse
// transpose times n is (n0 (a1 x a2) + n1 (a2 x a0) + n2 (a0 x a1)) / det A,
// so no inverse is needed for each vertex. A zero result stays zero.
inline void eye_normal(const float *mv, const float *n, float *out)
{
	const float *a0 = mv, *a1 = mv + 4, *a2 = mv + 8;
	const float c0[3] = {a1[1] * a2[2] - a1[2] * a2[1], a1[2] * a2[0] - a1[0] * a2[2], a1[0] * a2[1] - a1[1] * a2[0]};
	const float c1[3] = {a2[1] * a0[2] - a2[2] * a0[1], a2[2] * a0[0] - a2[0] * a0[2], a2[0] * a0[1] - a2[1] * a0[0]};
	const float c2[3] = {a0[1] * a1[2] - a0[2] * a1[1], a0[2] * a1[0] - a0[0] * a1[2], a0[0] * a1[1] - a0[1] * a1[0]};
	const float det = a0[0] * c0[0] + a0[1] * c0[1] + a0[2] * c0[2];
	float r[3];
	for (int i = 0; i < 3; i++)
		r[i] = n[0] * c0[i] + n[1] * c1[i] + n[2] * c2[i];
	if (det != 0)
		for (int i = 0; i < 3; i++)
			r[i] /= det;
	const float len = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
	for (int i = 0; i < 3; i++)
		out[i] = len > 0 ? r[i] / len : 0;
}

// GL_SPHERE_MAP: s and t for a vertex at eye coordinates e (its x, y and z
// are used) with unit eye normal n. The reflection of the eye's direction
// u about n gives r; s and t are its x and y on the sphere's map.
inline void sphere_map(const float *e, const float *n, float &s, float &t)
{
	const float len = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
	const float u[3] = {len > 0 ? e[0] / len : 0, len > 0 ? e[1] / len : 0, len > 0 ? e[2] / len : 0};
	const float d = n[0] * u[0] + n[1] * u[1] + n[2] * u[2];
	const float r[3] = {u[0] - 2 * d * n[0], u[1] - 2 * d * n[1], u[2] - 2 * d * n[2]};
	const float m = 2 * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1) * (r[2] + 1));
	s = m != 0 ? r[0] / m + 0.5f : 0.5f;
	t = m != 0 ? r[1] / m + 0.5f : 0.5f;
}

// GL_REFLECTION_MAP_NV: the reflection r of the eye's direction to a
// vertex at eye coordinates e about its unit eye normal n, as sphere
// mapping has it
inline void reflection(const float *e, const float *n, float *r)
{
	const float len = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
	const float u[3] = {len > 0 ? e[0] / len : 0, len > 0 ? e[1] / len : 0, len > 0 ? e[2] / len : 0};
	const float d = n[0] * u[0] + n[1] * u[1] + n[2] * u[2];
	for (int i = 0; i < 3; i++)
		r[i] = u[i] - 2 * d * n[i];
}

}	// namespace gl_texgen

#endif
