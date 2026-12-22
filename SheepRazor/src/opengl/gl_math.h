/*
 *  gl_math.h - Matrices and small arithmetic for the OpenGL state machine
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_MATH_H
#define GL_MATH_H

#include <cmath>
#include <string.h>

namespace gl {

inline float clamp01(float x)
{
	return x < 0 ? 0 : x > 1 ? 1 : x;
}


// --- Matrices, column by column as OpenGL keeps them ---

struct Matrix {
	float m[16];
};

const Matrix IDENTITY = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};

inline Matrix mul(const Matrix &a, const Matrix &b)
{
	Matrix r;
	for (int c = 0; c < 4; c++)
		for (int i = 0; i < 4; i++)
			r.m[c * 4 + i] = a.m[i] * b.m[c * 4] + a.m[4 + i] * b.m[c * 4 + 1]
				+ a.m[8 + i] * b.m[c * 4 + 2] + a.m[12 + i] * b.m[c * 4 + 3];
	return r;
}

inline void transform(const Matrix &a, const float *v, float *r)
{
	for (int i = 0; i < 4; i++)
		r[i] = a.m[i] * v[0] + a.m[4 + i] * v[1] + a.m[8 + i] * v[2] + a.m[12 + i] * v[3];
}

inline bool is_identity(const Matrix &a)
{
	return memcmp(&a, &IDENTITY, sizeof(a)) == 0;
}

// The determinant of the 3 by 3 minor of a (column-major) matrix that is
// left when row 'row' and column 'col' are removed
inline double minor3(const float *m, int row, int col)
{
	double s[3][3];
	for (int r = 0, rr = 0; r < 4; r++) {
		if (r == row)
			continue;
		for (int c = 0, cc = 0; c < 4; c++) {
			if (c != col)
				s[rr][cc++] = m[c * 4 + r];
		}
		rr++;
	}
	return s[0][0] * (s[1][1] * s[2][2] - s[1][2] * s[2][1])
		- s[0][1] * (s[1][0] * s[2][2] - s[1][2] * s[2][0])
		+ s[0][2] * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
}

// The inverse of a, by cofactors. False if a is singular.
inline bool invert(const Matrix &a, Matrix &r)
{
	double det = 0;
	for (int c = 0; c < 4; c++)
		det += a.m[c * 4] * ((c & 1) ? -1 : 1) * minor3(a.m, 0, c);
	if (det == 0 || !std::isfinite(det))
		return false;
	for (int row = 0; row < 4; row++)
		for (int col = 0; col < 4; col++) {
			// Inverse[row][col] is the cofactor of [col][row] over the determinant
			const double cof = (((row + col) & 1) ? -1 : 1) * minor3(a.m, col, row);
			r.m[col * 4 + row] = (float)(cof / det);
		}
	return true;
}

}

#endif
