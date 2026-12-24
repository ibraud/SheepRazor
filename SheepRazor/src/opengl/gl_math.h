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


// --- The matrices glTranslate, glScale, glRotate, glOrtho and glFrustum multiply by ---

inline Matrix translation(float x, float y, float z)
{
	Matrix m = IDENTITY;
	m.m[12] = x; m.m[13] = y; m.m[14] = z;
	return m;
}

inline Matrix scaling(float x, float y, float z)
{
	Matrix m = IDENTITY;
	m.m[0] = x; m.m[5] = y; m.m[10] = z;
	return m;
}

// A turn of 'degrees' about the axis (x, y, z). Always true.
inline bool rotation(double degrees, double x, double y, double z, Matrix &m)
{
	// As Apple's OpenGL 1.2.4 was measured: the sine and cosine in single
	// precision (the cosine of 90 degrees is -4.37e-08), and an axis of no
	// length taken as x
	const double len = sqrt(x * x + y * y + z * z);
	if (len == 0) {
		x = 1;
		y = z = 0;
	} else {
		x /= len; y /= len; z /= len;
	}
	const float rf = (float)degrees * 0.017453292f;
	const double s = sinf(rf), co = cosf(rf), t = 1 - co;
	m = IDENTITY;
	m.m[0] = (float)(x * x * t + co);     m.m[4] = (float)(x * y * t - z * s); m.m[8] = (float)(x * z * t + y * s);
	m.m[1] = (float)(y * x * t + z * s); m.m[5] = (float)(y * y * t + co);     m.m[9] = (float)(y * z * t - x * s);
	m.m[2] = (float)(x * z * t - y * s); m.m[6] = (float)(y * z * t + x * s); m.m[10] = (float)(z * z * t + co);
	return true;
}

// The caller has checked that no two opposite planes are the same
inline Matrix ortho(double l, double r, double b, double t, double n, double f)
{
	Matrix m = IDENTITY;
	m.m[0] = (float)(2 / (r - l));
	m.m[5] = (float)(2 / (t - b));
	m.m[10] = (float)(-2 / (f - n));
	m.m[12] = (float)(-(r + l) / (r - l));
	m.m[13] = (float)(-(t + b) / (t - b));
	m.m[14] = (float)(-(f + n) / (f - n));
	return m;
}

inline Matrix frustum(double l, double r, double b, double t, double n, double f)
{
	Matrix m = IDENTITY;
	m.m[0] = (float)(2 * n / (r - l));
	m.m[5] = (float)(2 * n / (t - b));
	m.m[8] = (float)((r + l) / (r - l));
	m.m[9] = (float)((t + b) / (t - b));
	m.m[10] = (float)(-(f + n) / (f - n));
	m.m[11] = -1;
	m.m[14] = (float)(-2 * f * n / (f - n));
	m.m[15] = 0;
	return m;
}

}

#endif
