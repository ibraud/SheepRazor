/*
 *  gl_raster.cpp - glRasterPos, glDrawPixels, glBitmap, glReadPixels and pixel storage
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
 *  Raster images are textures drawn as rectangles. One of the files here
 *  that call the GPU.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"
#include "gl_pixels.h"
#include "gl_primitive.h"

#include <cmath>

namespace gl {

// --- glReadPixels ---

static void read_pixels(Context *c, const Arg *a)
{
	const int x = (int32)a[0].u, y = (int32)a[1].u, w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 format = a[4].u, type = a[5].u, dst = a[6].u;
	if (type != GL_UNSIGNED_BYTE || (format != GL_RGBA && format != GL_RGB && format != GL_BGRA_EXT)) {
		Missing("glReadPixels of this format or type");
		return;
	}
	if (!c->target || w <= 0 || h <= 0 || dst == 0)
		return;
	std::vector<uint32> pic(c->w * c->h);
	if (!gpu::Finish(c->target, &pic[0]))
		return;
	const int n = format == GL_RGB ? 3 : 4;
	const int row_length = c->ca.pack_row_length > 0 ? c->ca.pack_row_length : w;
	const int align = c->ca.pack_alignment;
	const uint32 row_bytes = (row_length * n + align - 1) / align * align;
	const uint32 start = dst + c->ca.pack_skip_rows * row_bytes + c->ca.pack_skip_pixels * n;
	if (!readable(start, (h - 1) * row_bytes + w * n))
		return;
	uint8 *out = host_addr(start);
	for (int j = 0; j < h; j++) {
		const int gy = y + j;
		uint8 *p = out + j * row_bytes;
		for (int i = 0; i < w; i++, p += n) {
			const int gx = x + i;
			if (gx < 0 || gy < 0 || gx >= c->w || gy >= c->h)
				continue;
			const uint32 px = pic[(c->h - 1 - gy) * c->w + gx];
			const uint8 r = px >> 16, g = px >> 8, b = px, al = px >> 24;
			if (format == GL_BGRA_EXT) {
				p[0] = b; p[1] = g; p[2] = r; p[3] = al;
			} else {
				p[0] = r; p[1] = g; p[2] = b;
				if (n == 4)
					p[3] = al;
			}
		}
	}
}

// --- Raster position, glDrawPixels and glBitmap ---

// glRasterPos: the position through the matrices into window coordinates.
// It is valid only inside the clip volume; the colour is the current one.
void raster_pos(Context *c, const float *v)
{
	Vtx x;
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	make_vtx(c, v, c->a.normal, c->a.color, cur, x);
	const float *q = x.c;
	const bool inside = q[3] > 0 && fabsf(q[0]) <= q[3] && fabsf(q[1]) <= q[3] && fabsf(q[2]) <= q[3];
	c->a.raster_valid = inside;
	if (!inside) {		// The texture coordinates are taken all the same, as they are
		memcpy(c->a.k.raster_texcoord, c->a.tu[0].texcoord, sizeof(c->a.k.raster_texcoord));
		return;
	}
	// What goes with the position, as Apple's glGet gives it: 1/w for the
	// position's w, the texture coordinates, and the eye coordinate z for
	// the distance
	select_raster_pos(c);
	c->a.k.raster_w = 1 / q[3];
	for (int i = 0; i < 4; i++)		// s, t and q over w; r as it is
		c->a.k.raster_texcoord[i] = c->a.tu[0].texcoord[i] * (i == 2 ? 1 : c->a.k.raster_w);
	c->a.k.raster_distance = x.ez;
	WinV w;
	to_window(c->a, x, w);
	c->a.raster_pos[0] = w.x;
	c->a.raster_pos[1] = w.y;
	c->a.raster_pos[2] = w.z;
	// Lit, when lighting is on: the vertex's colour then comes from the light
	memcpy(c->a.raster_color, c->a.lit.lighting ? x.col : c->a.color, sizeof(c->a.raster_color));
}

// A rectangle of window pixels from (x0, y0) to (x1, y1), y up, at depth z,
// with the texture stretched over it: (0, 0) at (x0, y0), (1, 1) at (x1, y1).
// Each vertex has colour 'col' (r, g, b, a) and the colour scale 'kd'.
static void draw_texture_rect(Context *c, const gpu::State &s, float x0, float y0, float x1, float y1, float z,
	const float *col, const float *kd)
{
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	const float us[4] = {0, 1, 1, 0}, vs[4] = {0, 0, 1, 1};
	gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i];
		q[i].y = c->h - ys[i];
		q[i].z = z;
		q[i].inv_w = 1;
		q[i].r = col[0]; q[i].g = col[1]; q[i].b = col[2]; q[i].a = col[3];
		q[i].u = us[i];
		q[i].v = vs[i];
		q[i].kr = kd[0]; q[i].kg = kd[1]; q[i].kb = kd[2];
	}
	const gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	gpu::Draw(c->target, s, tri, 6);
}

// glDrawPixels: the image becomes a texture, drawn over its zoomed
// rectangle from the raster position with the guest's blending, depth and
// alpha tests. Nearest sampling gives the pixels back unchanged.
static void draw_pixels(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const uint32 format = a[2].u, type = a[3].u, pixels = a[4].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	const int bytes = gl_pixels::raster_pixel_bytes(format, type);
	if (bytes == 0) {
		Missing("glDrawPixels of this format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return;
	}
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid || pixels == 0)
		return;
	if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}

	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const uint32 align = c->ca.unpack_alignment;
	const uint32 row_bytes = ((uint32)row_length * bytes + align - 1) / align * align;
	const uint32 start = pixels + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * bytes;
	if (!readable(start, (h - 1) * row_bytes + w * bytes))
		return;

	const float zx = c->a.zoom[0], zy = c->a.zoom[1];
	if (zx == 0 || zy == 0)
		return;
	std::vector<uint32> &image = c->pixels;
	image.resize(w * h);
	gl_pixels::raster_unpack(Mac2HostAddr(start), w, h, row_bytes, format, type, c->ca.unpack_swap, &image[0]);

	void *tex = gpu::TextureNew(w, h, &image[0]);
	if (!tex)
		return;
	gpu::State s;
	Env env;
	if (make_state(c, s, env)) {
		// The guest's texture, if any, does not apply: the image is the texture, unmodulated.
		// The viewport does not clip pixels; the scissor box does.
		set_scissor(c, s, false);
		s.texture = tex;
		s.tex_op = 0;
		s.filter = false;
		s.sample = 0;
		s.max_level = 0;
		const float x0 = floorf(c->a.raster_pos[0] + 0.5f), y0 = floorf(c->a.raster_pos[1] + 0.5f);
		const float white4[4] = {1, 1, 1, 1}, white3[3] = {1, 1, 1};
		draw_texture_rect(c, s, x0, y0, x0 + w * zx, y0 + h * zy, c->a.raster_pos[2], white4, white3);
	}
	gpu::TextureDelete(tex);
}

// Whether an alpha passes the alpha test of a state (in the engine's numbering)
static bool alpha_passes(const gpu::State &s, float alpha)
{
	switch (s.alpha_func) {
	case 1: return alpha < s.alpha_ref;
	case 2: return alpha == s.alpha_ref;
	case 3: return alpha <= s.alpha_ref;
	case 4: return alpha > s.alpha_ref;
	case 5: return alpha != s.alpha_ref;
	case 6: return alpha >= s.alpha_ref;
	case 8: return false;
	}
	return true;
}

// Draws glBitmap's bits at the raster position. Each fragment is the raster
// colour with the raster alpha, so the guest's blending applies as it does
// to any fragment. Where a bit is clear the shader discards it, and the
// guest's alpha test is decided once here, as the raster alpha is the same
// for every fragment. False if the pixel storage makes the call an error.
static bool bitmap_draw(Context *c, int w, int h, float xorig, float yorig, uint32 bitmap)
{
	if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const uint32 align = c->ca.unpack_alignment;
	const uint32 row_bytes = ((row_length + 7) / 8 + align - 1) / align * align;
	const int skip = c->ca.unpack_skip_pixels;
	const uint32 start = bitmap + c->ca.unpack_skip_rows * row_bytes;
	if (!readable(start, (h - 1) * row_bytes + (skip + w + 7) / 8))
		return true;
	gpu::State s;
	Env env;
	const float ra = c->a.raster_color[3];
	if (!make_state(c, s, env) || !alpha_passes(s, ra))
		return true;

	std::vector<uint8> cov(w * h);
	gl_pixels::bitmap_unpack(Mac2HostAddr(start), w, h, row_bytes, skip, c->ca.unpack_lsb, &cov[0]);
	std::vector<uint32> image(w * h);
	for (int i = 0; i < w * h; i++)
		image[i] = cov[i] ? 0xffffffffu : 0x00ffffffu;
	void *tex = gpu::TextureNew(w, h, &image[0]);
	if (!tex)
		return true;
	// Where a bit is clear the alpha is zero, and the shader discards it
	set_scissor(c, s, false);
	s.texture = tex;
	s.tex_op = 1;				// Modulated: white texels times the raster colour
	s.filter = false;
	s.sample = 0;
	s.max_level = 0;
	s.alpha_func = 4;			// Discard where the alpha is not above zero
	s.alpha_ref = 0;
	const float x0 = floorf(c->a.raster_pos[0] - xorig + 0.5f);
	const float y0 = floorf(c->a.raster_pos[1] - yorig + 0.5f);
	const float col[4] = {1, 1, 1, ra}, *kd = c->a.raster_color;
	draw_texture_rect(c, s, x0, y0, x0 + w, y0 + h, c->a.raster_pos[2], col, kd);
	gpu::TextureDelete(tex);
	return true;
}

// glBitmap: the bits become a texture of white pixels that are opaque where
// a bit is set (see bitmap_draw). The raster position then moves by (xmove,
// ymove), whether or not it is valid.
static void draw_bitmap(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const float xorig = (float)a[2].d, yorig = (float)a[3].d, xmove = (float)a[4].d, ymove = (float)a[5].d;
	const uint32 bitmap = a[6].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (c->rm.mode != GL_RENDER)		// Not drawn: the position, then its move as ever
		feedback_raster(c, GL_BITMAP_TOKEN);
	else if (c->target && c->list_mode != GL_COMPILE && c->a.raster_valid && w > 0 && h > 0 && bitmap != 0
		&& !bitmap_draw(c, w, h, xorig, yorig, bitmap))
		return;
	c->a.raster_pos[0] += xmove;
	c->a.raster_pos[1] += ymove;
}


// --- Calls ---

static uint32 on_PixelStore(Context *c, int f, const Arg *a)
{
	const int32 v = f == F_glPixelStorei ? (int32)a[1].u : (int32)a[1].d;
	ClientAttribs &ca = c->ca;
	switch (a[0].u) {
	case GL_UNPACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.unpack_alignment = v; break;
	case GL_UNPACK_ROW_LENGTH: ca.unpack_row_length = v; break;
	case GL_UNPACK_SKIP_ROWS: ca.unpack_skip_rows = v; break;
	case GL_UNPACK_SKIP_PIXELS: ca.unpack_skip_pixels = v; break;
	case GL_UNPACK_SWAP_BYTES: ca.unpack_swap = v != 0; break;
	case GL_UNPACK_LSB_FIRST: ca.unpack_lsb = v != 0; break;
	case GL_PACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.pack_alignment = v; break;
	case GL_PACK_ROW_LENGTH: ca.pack_row_length = v; break;
	case GL_PACK_SKIP_ROWS: ca.pack_skip_rows = v; break;
	case GL_PACK_SKIP_PIXELS: ca.pack_skip_pixels = v; break;
	case GL_PACK_SWAP_BYTES: ca.pack_swap = v != 0; break;
	case GL_PACK_LSB_FIRST: ca.pack_lsb = v != 0; break;
	}
	return 0;
}

static uint32 on_ReadPixels(Context *c, int, const Arg *a)
{
	read_pixels(c, a);
	return 0;
}

static uint32 on_DrawPixels(Context *c, int, const Arg *a)
{
	if (c->rm.mode != GL_RENDER) {
		feedback_raster(c, GL_DRAW_PIXEL_TOKEN);
		return 0;
	}
	draw_pixels(c, a);
	return 0;
}

static uint32 on_Bitmap(Context *c, int, const Arg *a)
{
	draw_bitmap(c, a);
	return 0;
}

static uint32 on_PixelZoom(Context *c, int, const Arg *a)
{
	c->a.zoom[0] = (float)a[0].d;
	c->a.zoom[1] = (float)a[1].d;
	return 0;
}

static uint32 on_CopyPixels(Context *c, int, const Arg *)
{
	if (c->rm.mode != GL_RENDER) {
		feedback_raster(c, GL_COPY_PIXEL_TOKEN);
		return 0;
	}
	Missing("glCopyPixels");
	return 0;
}

const CallEntry raster_calls[] = {
	{F_glPixelStorei, on_PixelStore},
	{F_glPixelStoref, on_PixelStore},
	{F_glReadPixels, on_ReadPixels},
	{F_glDrawPixels, on_DrawPixels},
	{F_glBitmap, on_Bitmap},
	{F_glPixelZoom, on_PixelZoom},
	{F_glCopyPixels, on_CopyPixels},
	{-1, NULL}
};

}	// namespace gl
