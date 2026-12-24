/*
 *  gl_texgen.cpp - glTexGen and glGetTexGen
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
#include "gl_texgen.h"

namespace gl {

// --- glTexGen ---


// glTexGen{dfi} and glTexGen{dfi}v. An eye plane is taken through the
// inverse of the modelview matrix as it is now, as the spec says; a
// singular matrix leaves the plane as given.
static void tex_gen(Context *c, int f, const Arg *a)
{
	const bool vec = f == F_glTexGendv || f == F_glTexGenfv || f == F_glTexGeniv;
	const bool dbl = f == F_glTexGend || f == F_glTexGendv;
	const bool integer = f == F_glTexGeni || f == F_glTexGeniv;
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	TexGen &g = c->a.tu[c->active_unit].texgen[coord - GL_S];
	const int n = pname == GL_TEXTURE_GEN_MODE ? 1 : 4;
	double v[4] = {0, 0, 0, 0};
	if (vec) {
		if (a[2].u == 0 || !readable(a[2].u, n * (dbl ? 8 : 4)))
			return;
		const uint8 *p = host_addr(a[2].u);
		for (int i = 0; i < n; i++)
			v[i] = dbl ? bed(p + 8 * i) : integer ? (double)(int32)be32(p + 4 * i) : (double)bef(p + 4 * i);
	} else
		v[0] = integer ? (double)(int32)a[2].u : a[2].d;

	if (pname != GL_TEXTURE_GEN_MODE && !vec) {		// A plane given as one value (see check_TexGen)
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_TEXTURE_GEN_MODE) {
		const uint32 mode = (uint32)(int32)v[0];
		if (mode != GL_EYE_LINEAR && mode != GL_OBJECT_LINEAR && mode != GL_SPHERE_MAP && mode != GL_REFLECTION_MAP_NV
				&& mode != GL_NORMAL_MAP_NV)
			set_error(c, GL_INVALID_ENUM);
		else
			g.mode = mode;
		return;
	}
	float p[4];
	for (int i = 0; i < 4; i++)
		p[i] = (float)v[i];
	if (pname == GL_OBJECT_PLANE)
		memcpy(g.object_plane, p, sizeof(p));
	else {
		float inv[16];
		if (gl_texgen::invert(c->stacks[0].back().m, inv))
			gl_texgen::through_inverse(inv, p, g.eye_plane);
		else
			memcpy(g.eye_plane, p, sizeof(p));
	}
}

static uint32 on_TexGen(Context *c, int f, const Arg *a)
{
	tex_gen(c, f, a);
	return 0;
}

const CallEntry texgen_calls[] = {
	{F_glTexGend, on_TexGen},
	{F_glTexGendv, on_TexGen},
	{F_glTexGenf, on_TexGen},
	{F_glTexGenfv, on_TexGen},
	{F_glTexGeni, on_TexGen},
	{F_glTexGeniv, on_TexGen},
	{-1, NULL}
};

}	// namespace gl
