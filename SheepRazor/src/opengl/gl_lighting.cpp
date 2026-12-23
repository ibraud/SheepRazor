/*
 *  gl_lighting.cpp - glLight, glLightModel, glMaterial and glColorMaterial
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

// --- Lighting ---

// How many values a light parameter takes, 0 for a name it does not have
static int light_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION:
		return 4;
	case GL_SPOT_DIRECTION:
		return 3;
	case GL_SPOT_EXPONENT: case GL_SPOT_CUTOFF: case GL_CONSTANT_ATTENUATION:
	case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		return 1;
	}
	return 0;
}

// How many values a material parameter takes; COLOR_INDEXES is accepted and not used
static int material_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE:
		return 4;
	case GL_SHININESS:
		return 1;
	case GL_COLOR_INDEXES:
		return 3;
	}
	return 0;
}

// The values of a parameter call: n of them, floats, or integers (which are
// normalised when they are colours). False, with an error, if they are not in RAM.
static bool read_params(Context *c, uint32 addr, int n, bool ints, bool colour, float *out)
{
	if (addr == 0 || !readable(addr, 4 * n)) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const uint8 *p = host_addr(addr);
	for (int k = 0; k < n; k++)
		out[k] = ints ? read_value(p + 4 * k, GL_INT, colour) : bef(p + 4 * k);
	return true;
}

static void copy4(float *dst, const float *src)
{
	memcpy(dst, src, 4 * sizeof(float));
}

// glLight: n is the number of values v holds, which must be the number pname takes
static void light_param(Context *c, uint32 light, uint32 pname, const float *v, int n)
{
	if (light < GL_LIGHT0 || light >= GL_LIGHT0 + light::LIGHTS || light_count(pname) != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	light::Light &l = c->a.lit.light[light - GL_LIGHT0];
	const Matrix &mv = c->stacks[0].back();
	switch (pname) {
	case GL_AMBIENT: copy4(l.ambient, v); break;
	case GL_DIFFUSE: copy4(l.diffuse, v); break;
	case GL_SPECULAR: copy4(l.specular, v); break;
	case GL_POSITION:
		// Eye coordinates, as the modelview is now
		transform(mv, v, l.pos);
		break;
	case GL_SPOT_DIRECTION:
		light::transform_normal(mv.m, v, l.dir, true);
		break;
	case GL_SPOT_EXPONENT:
		// Over 128 is taken as 128, as Apple's does, where the specification refuses it
		if (v[0] < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.exponent = v[0] > 128 ? 128 : v[0];
		break;
	case GL_SPOT_CUTOFF:
		if ((v[0] < 0 || v[0] > 90) && v[0] != 180) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.cutoff = v[0];
		break;
	case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		if (v[0] < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		if (pname == GL_CONSTANT_ATTENUATION) l.kc = v[0];
		else if (pname == GL_LINEAR_ATTENUATION) l.kl = v[0];
		else l.kq = v[0];
		break;
	}
}

// glLightModel
static void light_model_param(Context *c, uint32 pname, const float *v, int n)
{
	if (pname == GL_LIGHT_MODEL_AMBIENT) {
		if (n != 4) {
			set_error(c, GL_INVALID_ENUM);
			return;
		}
		copy4(c->a.lit.ambient, v);
	} else if (pname == GL_LIGHT_MODEL_COLOR_CONTROL && n == 1) {
		c->a.lit.separate_specular = (uint32)v[0] == GL_SEPARATE_SPECULAR_COLOR;
	} else if (pname == GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE && n == 1) {
		c->a.k.specular_vector = c->a.lit.specular_vector = v[0] != 0;
	} else if ((pname == GL_LIGHT_MODEL_LOCAL_VIEWER || pname == GL_LIGHT_MODEL_TWO_SIDE) && n == 1) {
		if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
			c->a.lit.local_viewer = v[0] != 0;
		else if (pname == GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE)
			c->a.lit.specular_vector = v[0] != 0;		// GL_APPLE_specular_vector
		else
			c->a.lit.two_side = v[0] != 0;
	} else
		set_error(c, GL_INVALID_ENUM);
}

// glMaterial, for the faces given (GL_FRONT, GL_BACK or both)
static void material_param(Context *c, uint32 face, uint32 pname, const float *v, int n)
{
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	const int count = material_count(pname);
	if (count != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_SHININESS && (v[0] < 0 || v[0] > 128)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	light::Material *m[2];
	int nm = 0;
	if (face != GL_BACK)
		m[nm++] = &c->a.lit.front;
	if (face != GL_FRONT)
		m[nm++] = &c->a.lit.back;
	if (pname == GL_COLOR_INDEXES) {		// Kept for glGetMaterial; colour index lighting is not here
		for (int side = 0; side < 2; side++)
			if (face != (side ? GL_FRONT : GL_BACK))
				memcpy(c->a.k.color_indexes[side], v, 3 * sizeof(float));
		return;
	}
	for (int i = 0; i < nm; i++) {
		light::Material &mat = *m[i];
		switch (pname) {
		case GL_AMBIENT: copy4(mat.ambient, v); break;
		case GL_DIFFUSE: copy4(mat.diffuse, v); break;
		case GL_AMBIENT_AND_DIFFUSE: copy4(mat.ambient, v); copy4(mat.diffuse, v); break;
		case GL_SPECULAR: copy4(mat.specular, v); break;
		case GL_EMISSION: copy4(mat.emission, v); break;
		case GL_SHININESS: mat.shininess = v[0]; break;
		}
	}
}

// glColorMaterial: which faces and properties follow glColor while enabled
static void color_material(Context *c, uint32 face, uint32 mode)
{
	light::State &l = c->a.lit;
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	int props;
	switch (mode) {
	case GL_AMBIENT: props = light::CM_AMBIENT; break;
	case GL_DIFFUSE: props = light::CM_DIFFUSE; break;
	case GL_SPECULAR: props = light::CM_SPECULAR; break;
	case GL_EMISSION: props = light::CM_EMISSION; break;
	case GL_AMBIENT_AND_DIFFUSE: props = light::CM_AMBIENT | light::CM_DIFFUSE; break;
	default:
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	l.cm_front = face != GL_BACK;
	l.cm_back = face != GL_FRONT;
	l.cm_props = props;
	light::track_colour(l, c->a.color);
}

static uint32 on_Light(Context *c, int f, const Arg *a)
{
	const float v = f == F_glLightf ? (float)a[2].d : (float)(int32)a[2].u;
	light_param(c, a[0].u, a[1].u, &v, 1);
	return 0;
}

static uint32 on_Lightv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const int n = light_count(pname);
	float v[4];
	if (n == 0)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[2].u, n, f == F_glLightiv,
			pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR, v))
		light_param(c, a[0].u, pname, v, n);
	return 0;
}

static uint32 on_LightModel(Context *c, int f, const Arg *a)
{
	const float v = f == F_glLightModelf ? (float)a[1].d : (float)(int32)a[1].u;
	light_model_param(c, a[0].u, &v, 1);
	return 0;
}

static uint32 on_LightModelv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[0].u;
	const int n = pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1;
	float v[4];
	if (pname != GL_LIGHT_MODEL_AMBIENT && pname != GL_LIGHT_MODEL_LOCAL_VIEWER && pname != GL_LIGHT_MODEL_TWO_SIDE
			&& pname != GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE && pname != GL_LIGHT_MODEL_COLOR_CONTROL)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[1].u, n, f == F_glLightModeliv, n == 4, v))
		light_model_param(c, pname, v, n);
	return 0;
}

static uint32 on_Material(Context *c, int f, const Arg *a)
{
	const float v = f == F_glMaterialf ? (float)a[2].d : (float)(int32)a[2].u;
	material_param(c, a[0].u, a[1].u, &v, 1);
	return 0;
}

static uint32 on_Materialv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const int n = material_count(pname);
	float v[4];
	if (n == 0)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[2].u, n, f == F_glMaterialiv, n == 4, v))
		material_param(c, a[0].u, pname, v, n);
	return 0;
}

static uint32 on_ColorMaterial(Context *c, int, const Arg *a)
{
	color_material(c, a[0].u, a[1].u);
	return 0;
}

const CallEntry lighting_calls[] = {
	{F_glLightf, on_Light},
	{F_glLighti, on_Light},
	{F_glLightfv, on_Lightv},
	{F_glLightiv, on_Lightv},
	{F_glLightModelf, on_LightModel},
	{F_glLightModeli, on_LightModel},
	{F_glLightModelfv, on_LightModelv},
	{F_glLightModeliv, on_LightModelv},
	{F_glMaterialf, on_Material},
	{F_glMateriali, on_Material},
	{F_glMaterialfv, on_Materialv},
	{F_glMaterialiv, on_Materialv},
	{F_glColorMaterial, on_ColorMaterial},
	{-1, NULL}
};

}	// namespace gl
