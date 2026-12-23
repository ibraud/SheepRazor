/*
 *  gl_calls.h - What the files of the OpenGL state machine share: the call tables and a few functions
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_CALLS_H
#define GL_CALLS_H

#include "gl_state.h"

namespace gl {

// --- The calls ---

// What does a call: its number comes with it, for those that do several
typedef uint32 (*Handler)(Context *c, int f, const Arg *a);
struct CallEntry {
	int f;				// -1 ends a table
	Handler handler;
};

// Each file's calls. gl_context.cpp puts them into one table by number.
extern const CallEntry context_calls[], query_calls[], vertex_calls[], transform_calls[], modes_calls[], draw_calls[],
	texture_calls[], texgen_calls[], raster_calls[], lists_calls[], lighting_calls[], attrib_calls[], eval_calls[],
	feedback_calls[];

// gl_check.cpp: what is wrong with a call's arguments (an error, or 0), by the call's number; and the calls
// that may come between glBegin and glEnd
typedef uint32 (*Check)(Context *c, int f, const Arg *a);
extern Check call_checks[F_COUNT];
extern bool call_in_begin[F_COUNT];
void make_checks();
bool valid_capability(uint32 cap);			// Whether glEnable takes it

// The calls' names, and how many arguments each takes (gl_context.cpp)
extern const char *const call_names[];
extern const int call_nargs[];

// What the variants of glVertex, glColor and the rest are (gl_context.cpp
// fills the table before the first call)
enum { IM_NONE, IM_VERTEX, IM_COLOR, IM_TEXCOORD, IM_NORMAL, IM_MULTITEXCOORD, IM_RASTERPOS, IM_INDEX };
struct Immediate {
	uint8 what = IM_NONE;
	uint8 count = 0;
	uint32 type = 0;
	bool vector = false;
};
extern Immediate immediate[F_COUNT];


// --- What one file has for the others ---

// gl_texture.cpp
Texture *find_texture(Context *c, uint32 name);
const uint32 DEFAULT_1D = 0xfffffffe;		// The default 1D texture's place among the textures
Texture &target_texture(Context *c, uint32 target);	// GL_TEXTURE_1D or GL_TEXTURE_2D: the one bound to the active unit
uint32 texture_base_format(uint32 internal);	// Of an internal format, or 0 for one that is not
bool has_alpha(uint32 base);				// Whether a base format has alpha

// How an image lies in the guest's memory: values per pixel, bytes per
// value, per pixel and per row
struct ImageRows {
	int components, size, group;
	uint32 row_bytes;
};
bool image_rows(const ClientAttribs &ca, int w, uint32 format, uint32 type, ImageRows &r);

// gl_draw.cpp
int units_available();						// The texture units the engine draws
int stencil_op(uint32 o);					// In the engine's numbering, or -1
void set_scissor(Context *c, gpu::State &s, bool viewport);
bool make_state(Context *c, gpu::State &s, Env &env);
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n);

// gl_vertex.cpp: a vertex from a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v);

// gl_query.cpp: whether a capability is on
bool capability(const Context *c, uint32 cap);

// gl_lists.cpp: the calls a list does not keep (-1 ends them), and one call into the list being made
extern const int unlisted_calls[];
void record(Context *c, int f, const Arg *a);

// Which of red, green, blue and alpha a glPixelTransfer scale or bias is for
inline int transfer_channel(uint32 pname)
{
	return pname <= GL_RED_BIAS ? 0 : (int)(pname - GL_GREEN_SCALE) / 2 + 1;
}

// gl_raster.cpp
void raster_pos(Context *c, const float *v);

// gl_eval.cpp
int map_values(uint32 target, int &dim);	// The values of a glMap target (0: not one), and its dimensions
void init_maps(Context *c);

// gl_feedback.cpp: what would be drawn, in selection and feedback mode
void feedback_prims(Context *c, uint32 mode, const Vtx *v, int n);
void feedback_raster(Context *c, uint32 token);	// glBitmap, glDrawPixels, glCopyPixels
void select_raster_pos(Context *c);

}

#endif
