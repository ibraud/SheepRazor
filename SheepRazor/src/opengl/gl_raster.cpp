/*
 *  gl_raster.cpp - glRasterPos, glDrawPixels, glCopyPixels, glBitmap and glReadPixels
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
 *  that call the GPU. What is an error and where pixels land is Apple's
 *  OpenGL 1.2.4 as measured: tests/opengl/apple-*.txt.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"
#include "gl_pixel_names.h"
#include "gl_pixels.h"
#include "gl_primitive.h"

#include <cmath>

namespace gl {

// --- The picture read back ---

// The colours of window pixels (x, y) to (x + w, y + h), y up, as floats:
// four a pixel, the bottom row first. 'inside' gets 1 for each pixel that
// is in the window; the others are black. False if there is no picture.
bool read_colors(Context *c, int x, int y, int w, int h, std::vector<float> &rgba, std::vector<uint8> &inside)
{
	std::vector<uint32> &pic = c->pixels;
	pic.resize((size_t)c->w * c->h);
	if (!c->target || !gpu::Finish(c->target, &pic[0]))
		return false;
	rgba.assign((size_t)w * h * 4, 0.0f);
	inside.assign((size_t)w * h, 0);
	for (int j = 0; j < h; j++) {
		const int gy = y + j;
		if (gy < 0 || gy >= c->h)
			continue;
		for (int i = 0; i < w; i++) {
			const int gx = x + i;
			if (gx < 0 || gx >= c->w)
				continue;
			float *p = &rgba[((size_t)j * w + i) * 4];
			gl_image::from_argb(pic[(size_t)(c->h - 1 - gy) * c->w + gx], p);
			if (!c->format.alpha)
				p[3] = 1;
			inside[(size_t)j * w + i] = 1;
		}
	}
	return true;
}

// The error of a format and type that both pictures and textures give, or GL_NO_ERROR
uint32 image_error(uint32 format, uint32 type)
{
	if (type == GL_DOUBLE && gl_image::components(format))
		return GL_INVALID_ENUM;
	return gl_image::check(format, type);
}

// --- glReadPixels ---

// Unsigned bytes of red, green, blue and alpha in one of three orders, with
// nothing in the way: the picture's bytes as they are
static void read_bytes(Context *c, int x, int y, int w, int h, uint32 format, uint32 dst)
{
	std::vector<uint32> &pic = c->pixels;
	pic.resize((size_t)c->w * c->h);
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
			const uint8 r = px >> 16, g = px >> 8, b = px, al = c->format.alpha ? px >> 24 : 255;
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

static void read_pixels(Context *c, const Arg *a)
{
	const int x = (int32)a[0].u, y = (int32)a[1].u, w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 format = a[4].u, type = a[5].u, dst = a[6].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (const uint32 e = image_error(format, type)) {
		// This is not a colour index context: Apple's says so before it looks at the type
		set_error(c, format == GL_COLOR_INDEX && gl_image::type_bytes(type) ? GL_INVALID_OPERATION : e);
		return;
	}
	if (type == px::BITMAP && format == GL_STENCIL_INDEX) {
		set_error(c, GL_INVALID_ENUM);		// Apple's reads no stencil bitmaps
		return;
	}
	if (format == GL_COLOR_INDEX || (format == GL_STENCIL_INDEX && !c->stencil_ok)
		|| (format == GL_DEPTH_COMPONENT && !c->format.depth)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (!c->target || w == 0 || h == 0 || dst == 0)
		return;
	if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
		std::vector<float> &values = c->values;
		if (read_values(c, x, y, w, h, format == GL_STENCIL_INDEX, values))
			store_values(c, &values[0], w, h, format, type, dst);
		return;
	}
	if (type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == GL_RGB || format == GL_BGRA_EXT)
		&& c->a.transfer.plain()) {
		read_bytes(c, x, y, w, h, format, dst);
		return;
	}
	std::vector<uint8> inside;
	if (read_colors(c, x, y, w, h, c->colors, inside))
		store_colors(c, &c->colors[0], &inside[0], w, h, format, type, dst);
}

// --- Raster position, glDrawPixels and glBitmap ---

// glRasterPos: the position through the matrices into window coordinates.
// It is valid only inside the clip volume, and an invalid one leaves the
// rest as it was. The colour and unit 0's texture coordinates are the
// current ones; Apple's keeps the coordinates divided by the clip
// coordinate w, and gives 1/w as the position's fourth value.
void raster_pos(Context *c, const float *v)
{
	Vtx x;
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	make_vtx(c, v, c->a.normal, c->a.color, cur, x);
	const float *q = x.c;
	const bool inside = q[3] > 0 && fabsf(q[0]) <= q[3] && fabsf(q[1]) <= q[3] && fabsf(q[2]) <= q[3];
	c->a.raster_valid = inside;
	// The colour and texture coordinates are those of a position outside
	// too; the rest stays. Apple's keeps s, t and q divided by the clip
	// coordinate w, and r as it is.
	const float qw = q[3] != 0 ? q[3] : 1;
	for (int i = 0; i < 4; i++)
		c->a.raster_tex[i] = i == 2 ? c->a.tu[0].texcoord[i] : c->a.tu[0].texcoord[i] / qw;
	// Lit, when lighting is on: the vertex's colour then comes from the light
	memcpy(c->a.raster_color, c->a.lit.lighting ? x.col : c->a.color, sizeof(c->a.raster_color));
	memcpy(c->a.raster_secondary, x.sec, sizeof(c->a.raster_secondary));
	if (!inside)
		return;
	// What goes with the position, as Apple's glGet gives it: 1/w for the
	// position's w, and the eye coordinate z for the distance
	select_raster_pos(c);
	WinV w;
	to_window(c->a, x, w);
	c->a.raster_pos[0] = w.x;
	c->a.raster_pos[1] = w.y;
	c->a.raster_pos[2] = w.z;
	c->a.raster_w = 1 / q[3];
	c->a.raster_distance = x.ez;
}

// A rectangle of window pixels from (x0, y0) to (x1, y1), y up, at depth z,
// with the texture stretched over it: (0, 0) at (x0, y0), (1, 1) at (x1, y1).
// Each vertex has colour 'col' (r, g, b, a) and the colour scale 'kd'.
void draw_texture_rect(Context *c, const gpu::State &s, float x0, float y0, float x1, float y1, float z,
	const float *col, const float *kd, const float *sum)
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
	// The colour sum: three values added to every fragment's colour
	gpu::VertexMore more[6];
	if (sum)
		for (int i = 0; i < 6; i++) {
			more[i].sum_r = sum[0]; more[i].sum_g = sum[1]; more[i].sum_b = sum[2];
		}
	gpu::Draw(c->target, s, tri, 6, sum ? more : NULL);
}

// The raster position's secondary colour where the colour sum is on (EXT_secondary_color's 2.12 and 3.9), else NULL
static const float *raster_sum(const Context *c, const Env &env)
{
	return env.sum ? c->a.raster_secondary : NULL;
}

// Where a picture starts along one axis from the raster position 'pos'
// under the zoom 'z'. Unzoomed, at the pixel nearest the position, which
// Apple's finds by adding a half and cutting the fraction off (so -2 is
// pixel -1). Zoomed, a pixel gets the part of the picture that its near
// edge is in, in Apple's, where OpenGL says its centre; the rectangle is
// drawn nearly half a pixel on, so that the centres the GPU samples at
// are those edges. A zoom that turns the picture over stays OpenGL's.
float zoom_start(float pos, float z)
{
	if (z == 1)
		return (float)(int)(pos + 0.5f);
	return z > 0 ? pos + (0.5f - 1.0f / 32) : pos;
}

static void zoomed_rect(const Context *c, int w, int h, float &x0, float &y0, float &x1, float &y1)
{
	const float zx = c->a.zoom[0], zy = c->a.zoom[1];
	x0 = zoom_start(c->a.raster_pos[0], zx);
	y0 = zoom_start(c->a.raster_pos[1], zy);
	x1 = x0 + w * zx;
	y1 = y0 + h * zy;
}

// A picture of colours (0xAARRGGBB, the bottom row first) drawn from the
// raster position: it becomes a texture over its zoomed rectangle, with the
// guest's blending, depth, alpha and stencil tests. Nearest sampling gives
// the pixels back unchanged.
static void draw_image(Context *c, int w, int h, const uint32 *image)
{
	if (c->a.zoom[0] == 0 || c->a.zoom[1] == 0)
		return;
	void *tex = gpu::TextureNew(w, h, image);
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
		s.env1 = 0;
		s.texture1 = NULL;
		float x0, y0, x1, y1;
		zoomed_rect(c, w, h, x0, y0, x1, y1);
		const float white4[4] = {1, 1, 1, 1}, white3[3] = {1, 1, 1};
		draw_texture_rect(c, s, x0, y0, x1, y1, c->a.raster_pos[2], white4, white3, raster_sum(c, env));
	}
	gpu::TextureDelete(tex);
}

// Colours as floats into 0xAARRGGBB
static void to_pixels(const std::vector<float> &rgba, size_t pixels, std::vector<uint32> &image)
{
	image.resize(pixels);
	for (size_t i = 0; i < pixels; i++)
		image[i] = gl_image::argb(&rgba[i * 4]);
}

// glDrawPixels
static void draw_pixels(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const uint32 format = a[2].u, type = a[3].u, pixels = a[4].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (const uint32 e = image_error(format, type)) {
		set_error(c, e);
		return;
	}
	if ((format == GL_STENCIL_INDEX && !c->stencil_ok) || (format == GL_DEPTH_COMPONENT && !c->format.depth)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid || pixels == 0)
		return;
	if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
		if (image_values(c, pixels, w, h, format, type, c->values))
			draw_values(c, w, h, format == GL_STENCIL_INDEX, &c->values[0]);
		return;
	}

	std::vector<uint32> &image = c->pixels;
	const int bytes = gl_pixels::raster_pixel_bytes(format, type);
	if (bytes && c->a.transfer.plain()) {
		// The common ones, without the floats
		const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
		const uint32 align = c->ca.unpack_alignment;
		uint32 row_bytes = (uint32)row_length * bytes;
		if ((type == GL_UNSIGNED_BYTE ? 1u : 2u) < align)
			row_bytes = (row_bytes + align - 1) / align * align;
		const uint32 start = pixels + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * bytes;
		if (!readable(start, (h - 1) * row_bytes + w * bytes))
			return;
		image.resize((size_t)w * h);
		// The bytes of a packed pixel are not swapped: Apple's does not
		gl_pixels::raster_unpack(host_addr(start), w, h, row_bytes, format, type, false, &image[0]);
	} else {
		if (!image_colors(c, pixels, w, h, format, type, c->colors))
			return;
		to_pixels(c->colors, (size_t)w * h, image);
	}
	draw_image(c, w, h, &image[0]);
}

// glCopyPixels: the read buffer's pixels through the pixel transfer, drawn
// as glDrawPixels draws them. What is outside the window is black here
// (OpenGL leaves it undefined).
static void copy_pixels(Context *c, const Arg *a)
{
	const int x = (int32)a[0].u, y = (int32)a[1].u, w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 type = a[4].u;
	if (!c->a.raster_valid)
		return;			// Before anything is looked at, as Apple's: not even a type that is none is an error then
	if (type != px::COLOR && type != px::DEPTH && type != px::STENCIL) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if ((type == px::STENCIL && !c->stencil_ok) || (type == px::DEPTH && !c->format.depth)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid)
		return;
	if (type != px::COLOR) {
		std::vector<float> values;
		if (!read_values(c, x, y, w, h, type == px::STENCIL, values))
			return;
		if (type == px::STENCIL)
			gl_image::transfer_stencil(c->a.transfer, c->maps, &values[0], values.size());
		else
			gl_image::transfer_depth(c->a.transfer, &values[0], values.size());
		draw_values(c, w, h, type == px::STENCIL, &values[0]);
		return;
	}
	std::vector<uint8> inside;
	if (!read_colors(c, x, y, w, h, c->colors, inside))
		return;
	gl_image::transfer_colors(c->a.transfer, c->maps, &c->colors[0], (size_t)w * h);
	std::vector<uint32> image;
	to_pixels(c->colors, (size_t)w * h, image);
	draw_image(c, w, h, &image[0]);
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
	// The pixel the origin is in, not the nearest one
	const float x0 = floorf(c->a.raster_pos[0] - xorig);
	const float y0 = floorf(c->a.raster_pos[1] - yorig);
	const float col[4] = {1, 1, 1, ra}, *kd = c->a.raster_color;
	draw_texture_rect(c, s, x0, y0, x0 + w, y0 + h, c->a.raster_pos[2], col, kd, raster_sum(c, env));
	gpu::TextureDelete(tex);
	return true;
}

// glBitmap: the bits become a texture of white pixels that are opaque where
// a bit is set (see bitmap_draw). The raster position then moves by (xmove,
// ymove) if it is valid; Apple's leaves one that is not where it was.
static void draw_bitmap(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const float xorig = (float)a[2].d, yorig = (float)a[3].d, xmove = (float)a[4].d, ymove = (float)a[5].d;
	const uint32 bitmap = a[6].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (c->rm.mode != GL_RENDER)		// Not drawn: the position, then its move if it is valid
		feedback_raster(c, GL_BITMAP_TOKEN);
	if (!c->a.raster_valid)
		return;
	if (c->rm.mode == GL_RENDER && c->target && c->list_mode != GL_COMPILE && w > 0 && h > 0 && bitmap != 0
		&& !bitmap_draw(c, w, h, xorig, yorig, bitmap))
		return;
	c->a.raster_pos[0] += xmove;
	c->a.raster_pos[1] += ymove;
}


// --- Calls ---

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

static uint32 on_CopyPixels(Context *c, int, const Arg *a)
{
	if (c->rm.mode != GL_RENDER) {
		feedback_raster(c, GL_COPY_PIXEL_TOKEN);
		return 0;
	}
	copy_pixels(c, a);
	return 0;
}

const CallEntry raster_calls[] = {
	{F_glReadPixels, on_ReadPixels},
	{F_glDrawPixels, on_DrawPixels},
	{F_glBitmap, on_Bitmap},
	{F_glPixelZoom, on_PixelZoom},
	{F_glCopyPixels, on_CopyPixels},
	{-1, NULL}
};

}	// namespace gl
