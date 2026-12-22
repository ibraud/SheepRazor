/*
 *  gl_transform.cpp - The matrix calls of the OpenGL state machine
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

namespace gl {

static bool read_matrix(uint32 addr, bool dbl, Matrix &m)
{
	if (!readable(addr, dbl ? 128 : 64))
		return false;
	const uint8 *p = host_addr(addr);
	for (int i = 0; i < 16; i++)
		m.m[i] = dbl ? (float)bed(p + 8 * i) : bef(p + 4 * i);
	for (int i = 0; i < 16; i += 4)
		Note("column %d: %g %g %g %g", i / 4, m.m[i], m.m[i + 1], m.m[i + 2], m.m[i + 3]);
	return true;
}

static uint32 on_MatrixMode(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_MODELVIEW && a[0].u <= GL_TEXTURE)
		c->matrix_mode = a[0].u - GL_MODELVIEW;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

static uint32 on_LoadIdentity(Context *c, int, const Arg *)
{
	current_matrix(c) = IDENTITY;
	matrix_changed(c);
	return 0;
}

static uint32 on_LoadMatrix(Context *c, int f, const Arg *a)
{
	Matrix m;
	if (read_matrix(a[0].u, f == F_glLoadMatrixd, m)) {
		current_matrix(c) = m;
		matrix_changed(c);
	}
	return 0;
}

static uint32 on_MultMatrix(Context *c, int f, const Arg *a)
{
	Matrix m;
	if (read_matrix(a[0].u, f == F_glMultMatrixd, m))
		mult_matrix(c, m);
	return 0;
}

static uint32 on_PushMatrix(Context *c, int, const Arg *)
{
	std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
	if (s.size() >= STACK_DEPTH[c->matrix_mode])
		set_error(c, GL_STACK_OVERFLOW);
	else
		s.push_back(s.back());
	return 0;
}

static uint32 on_PopMatrix(Context *c, int, const Arg *)
{
	std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
	if (s.size() <= 1)
		set_error(c, GL_STACK_UNDERFLOW);
	else {
		s.pop_back();
		matrix_changed(c);
	}
	return 0;
}

static uint32 on_Translate(Context *c, int, const Arg *a)
{
	Matrix m = IDENTITY;
	m.m[12] = (float)a[0].d; m.m[13] = (float)a[1].d; m.m[14] = (float)a[2].d;
	mult_matrix(c, m);
	return 0;
}

static uint32 on_Scale(Context *c, int, const Arg *a)
{
	Matrix m = IDENTITY;
	m.m[0] = (float)a[0].d; m.m[5] = (float)a[1].d; m.m[10] = (float)a[2].d;
	mult_matrix(c, m);
	return 0;
}

static uint32 on_Rotate(Context *c, int, const Arg *a)
{
	double x = a[1].d, y = a[2].d, z = a[3].d;
	const double len = sqrt(x * x + y * y + z * z);
	if (len == 0)
		return 0;
	x /= len; y /= len; z /= len;
	const double r = a[0].d * M_PI / 180, s = sin(r), co = cos(r), t = 1 - co;
	Matrix m = IDENTITY;
	m.m[0] = (float)(x * x * t + co);     m.m[4] = (float)(x * y * t - z * s); m.m[8] = (float)(x * z * t + y * s);
	m.m[1] = (float)(y * x * t + z * s); m.m[5] = (float)(y * y * t + co);     m.m[9] = (float)(y * z * t - x * s);
	m.m[2] = (float)(x * z * t - y * s); m.m[6] = (float)(y * z * t + x * s); m.m[10] = (float)(z * z * t + co);
	mult_matrix(c, m);
	return 0;
}

static uint32 on_OrthoFrustum(Context *c, int f, const Arg *a)
{
	const double l = a[0].d, r = a[1].d, b = a[2].d, t = a[3].d, n = a[4].d, fa = a[5].d;
	if (l == r || b == t || n == fa || (f == F_glFrustum && (n <= 0 || fa <= 0))) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	Matrix m = IDENTITY;
	if (f == F_glOrtho) {
		m.m[0] = (float)(2 / (r - l));
		m.m[5] = (float)(2 / (t - b));
		m.m[10] = (float)(-2 / (fa - n));
		m.m[12] = (float)(-(r + l) / (r - l));
		m.m[13] = (float)(-(t + b) / (t - b));
		m.m[14] = (float)(-(fa + n) / (fa - n));
	} else {
		m.m[0] = (float)(2 * n / (r - l));
		m.m[5] = (float)(2 * n / (t - b));
		m.m[8] = (float)((r + l) / (r - l));
		m.m[9] = (float)((t + b) / (t - b));
		m.m[10] = (float)(-(fa + n) / (fa - n));
		m.m[11] = -1;
		m.m[14] = (float)(-2 * fa * n / (fa - n));
		m.m[15] = 0;
	}
	mult_matrix(c, m);
	return 0;
}

const CallEntry transform_calls[] = {
	{F_glMatrixMode, on_MatrixMode},
	{F_glLoadIdentity, on_LoadIdentity},
	{F_glLoadMatrixf, on_LoadMatrix},
	{F_glLoadMatrixd, on_LoadMatrix},
	{F_glMultMatrixf, on_MultMatrix},
	{F_glMultMatrixd, on_MultMatrix},
	{F_glPushMatrix, on_PushMatrix},
	{F_glPopMatrix, on_PopMatrix},
	{F_glTranslatef, on_Translate},
	{F_glTranslated, on_Translate},
	{F_glScalef, on_Scale},
	{F_glScaled, on_Scale},
	{F_glRotatef, on_Rotate},
	{F_glRotated, on_Rotate},
	{F_glOrtho, on_OrthoFrustum},
	{F_glFrustum, on_OrthoFrustum},
	{-1, NULL}
};

}	// namespace gl
