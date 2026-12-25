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
	feedback_calls[], pixelio_calls[], values_calls[], texture3d_calls[], compressed_calls[], imaging_calls[];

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
enum { IM_NONE, IM_VERTEX, IM_COLOR, IM_TEXCOORD, IM_NORMAL, IM_MULTITEXCOORD, IM_RASTERPOS, IM_INDEX, IM_SECONDARY };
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
Texture *find_texture_1d(Context *c, uint32 name);
Texture &target_texture(Context *c, uint32 target);	// GL_TEXTURE_1D or GL_TEXTURE_2D: the one bound to the active unit
uint32 texture_base_format(uint32 internal);	// Of an internal format, or 0 for one that is not
bool has_alpha(uint32 base);				// Whether a base format has alpha

// The combiner's values among glTexEnv's parameter names (the names of
// EXT_texture_env_combine), by what each takes
enum {
	COMBINE_NOT, COMBINE_FUNCTION_RGB, COMBINE_FUNCTION_ALPHA, COMBINE_SOURCE, COMBINE_OPERAND_RGB,
	COMBINE_OPERAND_ALPHA, COMBINE_SCALE
};
inline int combine_value(uint32 pname)
{
	if (pname == GL_COMBINE_RGB_EXT) return COMBINE_FUNCTION_RGB;
	if (pname == GL_COMBINE_ALPHA_EXT) return COMBINE_FUNCTION_ALPHA;
	if (pname == GL_RGB_SCALE_EXT || pname == GL_ALPHA_SCALE) return COMBINE_SCALE;
	if ((pname >= GL_SOURCE0_RGB_EXT && pname <= GL_SOURCE2_RGB_EXT) || (pname >= GL_SOURCE0_ALPHA_EXT && pname <= GL_SOURCE2_ALPHA_EXT))
		return COMBINE_SOURCE;
	if (pname >= GL_OPERAND0_RGB_EXT && pname <= GL_OPERAND2_RGB_EXT) return COMBINE_OPERAND_RGB;
	if (pname >= GL_OPERAND0_ALPHA_EXT && pname <= GL_OPERAND2_ALPHA_EXT) return COMBINE_OPERAND_ALPHA;
	return COMBINE_NOT;
}
// Where a unit keeps one of them, as a number: the scales are floats, and
// the rest names. 'scale' says which.
inline void *combine_slot(TexUnit &u, uint32 pname, bool &scale)
{
	scale = pname == GL_RGB_SCALE_EXT || pname == GL_ALPHA_SCALE;
	switch (combine_value(pname)) {
	case COMBINE_FUNCTION_RGB: return &u.combine_rgb;
	case COMBINE_FUNCTION_ALPHA: return &u.combine_alpha;
	case COMBINE_SCALE: return pname == GL_RGB_SCALE_EXT ? &u.rgb_scale : &u.alpha_scale;
	case COMBINE_SOURCE:
		return pname >= GL_SOURCE0_ALPHA_EXT ? &u.source_alpha[pname - GL_SOURCE0_ALPHA_EXT] : &u.source_rgb[pname - GL_SOURCE0_RGB_EXT];
	case COMBINE_OPERAND_RGB: return &u.operand_rgb[pname - GL_OPERAND0_RGB_EXT];
	case COMBINE_OPERAND_ALPHA: return &u.operand_alpha[pname - GL_OPERAND0_ALPHA_EXT];
	}
	return NULL;
}

// How an image lies in the guest's memory: values per pixel, bytes per
// value, per pixel and per row
struct ImageRows {
	int components, size, group;
	uint32 row_bytes;
};
bool image_rows(const ClientAttribs &ca, int w, uint32 format, uint32 type, ImageRows &r);

// gl_draw.cpp
int units_available();						// The texture units the engine draws
bool crossbar_available();					// Whether a combiner may take another unit's texture (ARB_texture_env_crossbar)
int stencil_op(uint32 o);					// In the engine's numbering, or -1
void select_buffers(Context *c);	// After a change to the draw or the read buffer's name (gl_context.cpp)
void set_scissor(Context *c, gpu::State &s, bool viewport);
bool make_state(Context *c, gpu::State &s, Env &env);
// 'cont': these go on from the vertices of the call before (a line strip's
// stipple and its tokens in feedback do not start again). 'back': the
// vertices' back colours, n of them, or NULL where they have none
// (two_sided()).
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n, bool cont = false, const VtxBack *back = NULL);
void draw_triangles(Context *c, const gpu::State &s, const gpu::Vertex *v, int n, const gpu::VertexMore *more = NULL);	// In make_state()'s state

// gl_vertex.cpp: a vertex from a position in object coordinates
// A vertex between glBegin and glEnd. c->prim holds as many as glBegin
// made room for; when it is full, prim_full() draws what can be drawn of
// them and keeps the rest (false: there is no room, and the vertex is lost).
extern size_t prim_most;					// Vertices glBegin makes room for; tests set it
bool prim_full(Context *c);
// 'back' is its back colours, where two_sided(), and else NULL.
inline void add_vertex(Context *c, const Vtx &v, const VtxBack *back = NULL)
{
	if (c->prim.size() == c->prim.capacity() && !prim_full(c))
		return;
	c->prim.push_back(v);
	if (back)
		c->prim_back.push_back(*back);
}
// 'back', where it is not NULL, gets the back colours, which lighting makes
// where two_sided() (see Vtx)
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v,
	VtxBack *back = NULL);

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
uint32 image_error(uint32 format, uint32 type);	// Of a format with a type, or GL_NO_ERROR
float zoom_start(float pos, float z);			// Where a picture starts along one axis
bool read_colors(Context *c, int x, int y, int w, int h, std::vector<float> &rgba, std::vector<uint8> &inside);
void draw_texture_rect(Context *c, const gpu::State &s, float x0, float y0, float x1, float y1, float z,
	const float *col, const float *kd, const float *sum = NULL);

// gl_pixelio.cpp: the guest's images through glPixelStore and glPixelTransfer, as floats
gl_image::Store unpack_store(const ClientAttribs &ca);
gl_image::Store pack_store(const ClientAttribs &ca);
bool transfer_image(Context *c, std::vector<float> &rgba, int &w, int &h, int dims, bool indices, bool clamp);
bool image_colors(Context *c, uint32 addr, int &w, int &h, uint32 format, uint32 type, std::vector<float> &rgba, int dims);
bool image_values(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, std::vector<float> &values);
bool store_colors(Context *c, float *rgba, const uint8 *written, int w, int h, uint32 format, uint32 type, uint32 addr,
	bool transfer = true);
bool store_values(Context *c, float *values, int w, int h, uint32 format, uint32 type, uint32 addr);

// gl_values.cpp: depths and stencil values of window pixels read and drawn, and the accumulation buffer
bool read_values(Context *c, int x, int y, int w, int h, bool stencil, std::vector<float> &values);
void draw_values(Context *c, int w, int h, bool stencil, const float *values);
void accum_clear(Context *c);					// glClear with GL_ACCUM_BUFFER_BIT
void stipple_polygons(Context *c, gpu::State &s);	// GL_POLYGON_STIPPLE

// gl_eval.cpp
int map_values(uint32 target, int &dim);	// The values of a glMap target (0: not one), and its dimensions
void init_maps(Context *c);

// gl_feedback.cpp: what would be drawn, in selection and feedback mode
void feedback_prims(Context *c, uint32 mode, const Vtx *v, int n, bool cont = false, const VtxBack *back = NULL);
void feedback_raster(Context *c, uint32 token);	// glBitmap, glDrawPixels, glCopyPixels
void select_raster_pos(Context *c, float z);

}

#endif
