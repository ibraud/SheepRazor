/*
 *  gl_primitive.h - From transformed vertices to the triangles the GPU draws
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_PRIMITIVE_H
#define GL_PRIMITIVE_H

#include "gl_state.h"

namespace gl {

// The fog factor OpenGL 1.1 gives a fragment at eye coordinate z, 0 to 1
float fog_factor(const Attribs &a, float ez);

// A vertex through the viewport and depth range: window coordinates, y up
void to_window(const Attribs &a, const Vtx &v, WinV &w);

// A window vertex of colour col added to as.out as the engine takes it:
// what the texture environment and fog in env do with a vertex's colour
// is done here
void emit_vertex(Assembly &as, const WinV &w, const float *col, const Env &env);
// What the vertex has for gpu::VertexMore, onto as.more (emit_vertex does this itself where env.more is set)
void emit_vertex_more(Assembly &as, const WinV &w, const Env &env);

// The enabled user clip planes into env, in clip coordinates under this
// projection matrix
void user_planes(const Attribs &a, const Matrix &projection, Env &env);

// The triangles of n vertices put together as glBegin's mode says, added to
// as.out in the target's pixels (as.height of them, y down). 'back': the
// vertices' back colours, n of them, or NULL where back faces take the
// front ones.
void assemble(const Attribs &a, const Env &env, uint32 mode, const Vtx *v, int n, Assembly &as, bool cont = false,
	const VtxBack *back = NULL);

}

#endif
