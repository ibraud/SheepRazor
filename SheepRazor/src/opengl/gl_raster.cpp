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

#include <algorithm>
#include <cmath>

namespace gl {

// --- The picture read back ---

// Window pixels (x, y) to (x + w, y + h), y up, that are in the window, read
// back into their places in c->pixels (the picture as gpu::Finish gives it,
// the top row first); the rest of c->pixels is left as it was. Only those
// pixels wait to come back from the GPU. False if there is no picture.
static bool read_part(Context *c, int x, int y, int w, int h)
{
	std::vector<uint32> &pic = c->pixels;
	pic.resize((size_t)c->w * c->h);
	const long long x0 = std::max<long long>(x, 0), x1 = std::min<long long>((long long)x + w, c->w);
	const long long y0 = std::max<long long>(y, 0), y1 = std::min<long long>((long long)y + h, c->h);
	if (x0 >= x1 || y0 >= y1)
		return true;
	return gpu::FinishRect(c->read, &pic[0], (int)x0, (int)(c->h - y1), (int)(x1 - x0), (int)(y1 - y0));
}

// The colours of window pixels (x, y) to (x + w, y + h), y up, as floats:
// four a pixel, the bottom row first. 'inside' gets 1 for each pixel that
// is in the window; the others are black. False if there is no picture.
bool read_colors(Context *c, int x, int y, int w, int h, std::vector<float> &rgba, std::vector<uint8> &inside)
{
	std::vector<uint32> &pic = c->pixels;
	if (!c->target || !read_part(c, x, y, w, h))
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

// The most pixels a glReadPixels, glDrawPixels, glCopyPixels or glBitmap
// works on: each is kept as floats and as a picture on the host, and w * h
// stays far inside an int. 4096 by 4096, twice the widest viewport each way.
const uint64 MOST_PIXELS = 1u << 24;

// GL_OUT_OF_MEMORY for an image of more pixels (OpenGL 1.2.1, 2.5: the
// state is then undefined, and nothing is drawn or written here)
static bool too_many_pixels(Context *c, int w, int h)
{
	if ((uint64)w * h <= MOST_PIXELS)
		return false;
	Note("%d by %d pixels: more than the %u kept", w, h, (unsigned)MOST_PIXELS);
	set_error(c, GL_OUT_OF_MEMORY);
	return true;
}

// --- glReadPixels ---

// Unsigned bytes of red, green, blue and alpha in one of three orders, with
// nothing in the way: the picture's bytes as they are
static void read_bytes(Context *c, int x, int y, int w, int h, uint32 format, uint32 dst)
{
	std::vector<uint32> &pic = c->pixels;
	if (!read_part(c, x, y, w, h))
		return;
	const gl_image::Layout l = gl_image::layout(pack_store(c->ca), w, h, format, GL_UNSIGNED_BYTE);
	const int n = l.group;
	if (!readable_at(dst, l.skip, l.bytes))
		return;
	uint8 *out = host_addr(dst + (uint32)l.skip);
	for (int j = 0; j < h; j++) {
		const int gy = y + j;
		uint8 *p = out + (size_t)j * l.row_bytes;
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
	if (format == GL_COLOR_INDEX || (format == GL_STENCIL_INDEX && !c->stencil_ok)
		|| (format == GL_DEPTH_COMPONENT && !c->format.depth)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (!c->target || w == 0 || h == 0 || dst == 0 || too_many_pixels(c, w, h))
		return;
	if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
		std::vector<float> &values = c->values;
		if (read_values(c, x, y, w, h, format == GL_STENCIL_INDEX, values))
			store_values(c, &values[0], w, h, format, type, dst);
		return;
	}
	const bool imaging = imaging_on(c);
	if (type == GL_UNSIGNED_BYTE && (format == GL_RGBA || format == GL_RGB || format == GL_BGRA_EXT)
		&& c->a.transfer.plain() && !imaging) {
		read_bytes(c, x, y, w, h, format, dst);
		return;
	}
	std::vector<uint8> inside;
	if (!read_colors(c, x, y, w, h, c->colors, inside))
		return;
	if (!imaging) {
		store_colors(c, &c->colors[0], &inside[0], w, h, format, type, dst);
		return;
	}
	// Through the imaging subset's stages (4.3.2: the whole pixel transfer).
	// Convolution can leave a smaller image, and that is what is written;
	// every pixel of it, those from outside the window too, whose values
	// OpenGL leaves open and which are black here.
	int rw = w, rh = h;
	if (transfer_image(c, c->colors, rw, rh, 2, false, false))
		store_colors(c, &c->colors[0], NULL, rw, rh, format, type, dst, false);
}

// --- Raster position, glDrawPixels and glBitmap ---

// glRasterPos (2.12): the position through the matrices into window
// coordinates, as a vertex goes. With it go the colour (lit, when lighting
// is on) and unit 0's texture coordinates, generated and through the
// texture matrix as a vertex's are, all four; the clip coordinate w; and
// the distance from the eye, for which the eye coordinate z stands, as it
// does for fog. A position outside the clip volume is not valid, and what
// goes with it is then undefined: here the colour and the texture
// coordinates are that position's, and the rest stays.
void raster_pos(Context *c, const float *v)
{
	Vtx x;
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	make_vtx(c, v, c->a.normal, c->a.color, cur, x);
	const float *q = x.c;
	const bool inside = q[3] > 0 && fabsf(q[0]) <= q[3] && fabsf(q[1]) <= q[3] && fabsf(q[2]) <= q[3];
	c->a.raster_valid = inside;
	c->a.raster_tex[0] = x.stq[0];
	c->a.raster_tex[1] = x.stq[1];
	c->a.raster_tex[2] = x.r;
	c->a.raster_tex[3] = x.stq[2];
	c->a.raster_tex1[0] = x.st1[0];
	c->a.raster_tex1[1] = x.st1[1];
	c->a.raster_tex1[2] = x.r1;
	c->a.raster_tex1[3] = x.st1[2];
	memcpy(c->a.raster_color, c->a.lit.lighting ? x.col : c->a.color, sizeof(c->a.raster_color));
	// The secondary colour is kept whether or not the sum is made now: the
	// highlights where lighting keeps them apart, 0 with other lighting,
	// and else the current one (a vertex has it only where the sum is made)
	for (int i = 0; i < 3; i++)
		c->a.raster_secondary[i] = sum_wanted(c->a) ? x.sec[i] : c->a.lit.lighting ? 0 : clamp01(c->a.secondary[i]);
	if (!inside)
		return;
	WinV w;
	to_window(c->a, x, w);
	select_raster_pos(c, w.z);
	c->a.raster_pos[0] = w.x;
	c->a.raster_pos[1] = w.y;
	c->a.raster_pos[2] = w.z;
	c->a.raster_w = q[3];
	c->a.raster_distance = fabsf(x.ez);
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
	draw_triangles(c, s, tri, 6, sum ? more : NULL);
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
		return (float)gl_image::to_int32(pos + 0.5f);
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

// Small pictures share a texture. glBitmap's, and glDrawPixels' and
// glCopyPixels' at a zoom of 1, of up to PICTURE_MOST pixels a side go
// side by side into one texture of the context's, in rows, each into
// texels that nothing has drawn from yet (gpu::TextureUpdateFresh). So a
// call makes no texture and waits for no draw, and a row of them goes to
// the GPU as one upload: nothing is put below a picture shorter than its
// row, where that upload writes 0. When the texture is full
// the next picture starts another, and the old one goes once the draws
// that use it have gone (gpu::TextureDelete). Unzoomed, every fragment
// samples the centre of a texel, as in a texture of the picture's size,
// so the pixels are the same. A zoomed picture, and one drawn as the
// texture itself (draw_plain), keeps a texture of its own.
const int PICTURE_SIDE = 1024, PICTURE_MOST = 256;

struct PicturePlace {
	void *texture;
	int x, y;			// The texel of the picture's first pixel
};

// The picture of w by h into the context's texture: false if it is to
// have a texture of its own
static bool picture_place(Context *c, int w, int h, const uint32 *image, PicturePlace &at)
{
	if (w > PICTURE_MOST || h > PICTURE_MOST)
		return false;
	if (c->picture_x + w > PICTURE_SIDE) {
		c->picture_x = 0;
		c->picture_y += c->picture_row;
		c->picture_row = 0;
	}
	if (!c->picture_texture || c->picture_y + h > PICTURE_SIDE) {
		if (c->picture_texture)
			gpu::TextureDelete(c->picture_texture);
		c->picture_texture = gpu::TextureNewLevels(PICTURE_SIDE, PICTURE_SIDE, 1);
		c->picture_x = c->picture_y = c->picture_row = 0;
		if (!c->picture_texture)
			return false;
	}
	at.texture = c->picture_texture;
	at.x = c->picture_x;
	at.y = c->picture_y;
	gpu::TextureUpdateFresh(at.texture, at.x, at.y, w, h, image);
	c->picture_x += w;
	if (h > c->picture_row)
		c->picture_row = h;
	return true;
}

// The fragments of a pixel rectangle (OpenGL 1.2.1, 3.6.4 and 3.7): the
// window pixels from (x0, y0) to (x1, y1), y up, under the picture 'tex',
// which the engine lays over them (gpu::State::image). Each fragment has
// the raster position's depth, texture coordinates and fog, and goes
// through texturing, fog and the tests in s like a fragment of a polygon.
// A mask (glBitmap) leaves the fragments where its alpha is set, in the
// raster colour; otherwise the picture's pixels are the colours. 'at' is
// where an unzoomed picture lies in the context's texture, or NULL where
// the picture is all of 'tex'.
static void draw_fragments(Context *c, gpu::State &s, const Env &env, void *tex, bool mask, float x0, float y0, float x1, float y1,
	const PicturePlace *at = NULL)
{
	const Attribs &a = c->a;
	// The viewport does not clip pixels; the scissor box does
	set_scissor(c, s, false);
	const float f = env.fog ? fog_factor(a, a.raster_distance) : 1;
	Env e = env;
	float col[4] = {1, 1, 1, 1};
	s.image = tex;
	if (at) {
		// A window pixel is a texel, and (x0, y0) is texel (at->x, at->y):
		// every number here is exact
		s.image_rect[0] = x0 - at->x;
		s.image_rect[1] = c->h - y0 + at->y;
		s.image_rect[2] = 1.0f / PICTURE_SIDE;
		s.image_rect[3] = -1.0f / PICTURE_SIDE;
	} else {
		s.image_rect[0] = x0;
		s.image_rect[1] = c->h - y0;
		s.image_rect[2] = 1 / (x1 - x0);
		s.image_rect[3] = -1 / (y1 - y0);
	}
	if (mask) {
		s.image_mode = gpu::IMAGE_MASK;
		memcpy(col, a.raster_color, sizeof(col));
	} else {
		// What emit() would do with a vertex's colour, the engine does with each pixel's
		s.image_mode = (uint8)(gpu::IMAGE_COLOR | (env.kd_color ? gpu::IMAGE_KD : 0) | (env.ks_color ? gpu::IMAGE_KS : 0)
			| (env.alpha_one ? gpu::IMAGE_ALPHA_ONE : 0) | (env.fog ? gpu::IMAGE_FOG : 0));
		for (int i = 0; i < 3; i++)
			s.image_fog[i] = (1 - f) * env.fog_rgb[i];
		s.image_fog[3] = f;
		e.kd_color = e.ks_color = e.alpha_one = e.fog = false;
	}
	const float *rt = a.raster_tex, *rt1 = a.raster_tex1;
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	Assembly as;
	as.height = c->h;
	// The third texture coordinates and the secondary colour go apart: the
	// fog takes its share of that colour whether or not the picture has
	// the fog in it already
	e.more = false;
	for (int i = 0; i < 4; i++) {
		WinV w;
		memset(&w, 0, sizeof(w));
		w.x = xs[i];
		w.y = ys[i];
		w.z = a.raster_pos[2];
		w.inv_w = 1;
		// The same at every fragment: s/q, t/q and r/q
		w.q = 1;
		w.s = rt[3] != 0 ? rt[0] / rt[3] : 0;
		w.t = rt[3] != 0 ? rt[1] / rt[3] : 0;
		w.r = rt[3] != 0 ? rt[2] / rt[3] : 0;
		w.s1 = rt1[0]; w.t1 = rt1[1]; w.r1 = rt1[2]; w.q1 = rt1[3];
		w.fog = f;
		w.sec = a.raster_secondary;
		emit_vertex(as, w, col, e);
		if (env.more)
			emit_vertex_more(as, w, env);
	}
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	gpu::Vertex tri[6];
	gpu::VertexMore more[6];
	for (int i = 0; i < 6; i++) {
		tri[i] = as.out[order[i]];
		if (env.more)
			more[i] = as.more[order[i]];
	}
	draw_triangles(c, s, tri, 6, env.more ? more : NULL);
}

// A picture drawn untextured, where the engine cannot lay one over the
// pixels (see gpu::TextureUnits): it is the texture itself
static void draw_plain(Context *c, gpu::State &s, void *tex, float x0, float y0, float x1, float y1, const float *col, const float *kd,
	const float *sum)
{
	Missing("texture and fog on the pixels of glBitmap and glDrawPixels (this build's Direct3D shaders have one sampler)");
	set_scissor(c, s, false);
	s.texture = tex;
	s.filter = false;
	s.sample = 0;
	s.hand = 0;
	s.max_level = 0;
	s.env1 = 0;
	s.texture1 = NULL;
	draw_texture_rect(c, s, x0, y0, x1, y1, c->a.raster_pos[2], col, kd, sum);
}

// A picture of colours (0xAARRGGBB, the bottom row first) drawn from the
// raster position, over its zoomed rectangle: one pixel of it for every
// window pixel whose centre is in that pixel's part of the rectangle.
static void draw_image(Context *c, int w, int h, const uint32 *image)
{
	if (c->a.zoom[0] == 0 || c->a.zoom[1] == 0)
		return;
	const bool units = gpu::TextureUnits() >= 2;
	PicturePlace at;
	const bool placed = units && c->a.zoom[0] == 1 && c->a.zoom[1] == 1 && picture_place(c, w, h, image, at);
	void *tex = placed ? at.texture : gpu::TextureNew(w, h, image);
	if (!tex)
		return;
	gpu::State s;
	Env env;
	if (make_state(c, s, env)) {
		float x0, y0, x1, y1;
		zoomed_rect(c, w, h, x0, y0, x1, y1);
		if (units)
			draw_fragments(c, s, env, tex, false, x0, y0, x1, y1, placed ? &at : NULL);
		else {
			const float white4[4] = {1, 1, 1, 1}, white3[3] = {1, 1, 1};
			s.tex_op = 0;
			draw_plain(c, s, tex, x0, y0, x1, y1, white4, white3, raster_sum(c, env));
		}
	}
	if (!placed)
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
	int w = (int32)a[0].u, h = (int32)a[1].u;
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
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid || pixels == 0
		|| too_many_pixels(c, w, h))
		return;
	if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
		if (image_values(c, pixels, w, h, format, type, c->values))
			draw_values(c, w, h, format == GL_STENCIL_INDEX, &c->values[0]);
		return;
	}

	std::vector<uint32> &image = c->pixels;
	const int bytes = gl_pixels::raster_pixel_bytes(format, type);
	if (bytes && c->a.transfer.plain() && !imaging_on(c) && !(c->ca.unpack_swap && type != GL_UNSIGNED_BYTE)) {
		// The common ones, without the floats. A pixel is a group of the
		// layout: three or four bytes, or one 16-bit value.
		const gl_image::Layout l = gl_image::layout(unpack_store(c->ca), w, h, format, type);
		if (!readable_at(pixels, l.skip, l.bytes))
			return;
		image.resize((size_t)w * h);
		// Rows are less than 2^32 bytes apart where there is more than one
		gl_pixels::raster_unpack(host_addr(pixels + (uint32)l.skip), w, h, (uint32)l.row_bytes, format, type, false, &image[0]);
	} else {
		// The whole pixel transfer; w and h are what convolution leaves
		if (!image_colors(c, pixels, w, h, format, type, c->colors, 2))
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
	const int x = (int32)a[0].u, y = (int32)a[1].u;
	int w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 type = a[4].u;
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
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid
		|| too_many_pixels(c, w, h))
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
	if (!transfer_image(c, c->colors, w, h, 2, false, true))
		return;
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
// for every fragment. False if the pixel storage or the size makes the call
// an error.
static bool bitmap_draw(Context *c, int w, int h, float xorig, float yorig, uint32 bitmap)
{
	if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const gl_image::Layout l = gl_image::layout(unpack_store(c->ca), w, h, GL_COLOR_INDEX, px::BITMAP);
	if (!readable_at(bitmap, l.skip, l.bytes))
		return true;
	if (too_many_pixels(c, w, h))
		return false;
	gpu::State s;
	Env env;
	const float ra = c->a.raster_color[3];
	if (!make_state(c, s, env))
		return true;
	const bool plain = gpu::TextureUnits() < 2;
	if (plain && !alpha_passes(s, ra))
		return true;

	const size_t pixels = (size_t)w * h;
	std::vector<uint8> cov(pixels);
	// Rows are less than 2^32 bytes apart where there is more than one
	gl_pixels::bitmap_unpack(host_addr(bitmap + (uint32)l.skip), w, h, (uint32)l.row_bytes, l.bit0, c->ca.unpack_lsb, &cov[0]);
	std::vector<uint32> image(pixels);
	for (size_t i = 0; i < pixels; i++)
		image[i] = cov[i] ? 0xffffffffu : 0x00ffffffu;
	PicturePlace at;
	const bool placed = !plain && picture_place(c, w, h, &image[0], at);
	void *tex = placed ? at.texture : gpu::TextureNew(w, h, &image[0]);
	if (!tex)
		return true;
	// The pixel the origin is in, not the nearest one
	const float x0 = floorf(c->a.raster_pos[0] - xorig);
	const float y0 = floorf(c->a.raster_pos[1] - yorig);
	if (!plain)
		draw_fragments(c, s, env, tex, true, x0, y0, x0 + w, y0 + h, placed ? &at : NULL);
	else {
		// Where a bit is clear the alpha is zero, and the shader discards it
		const float col[4] = {1, 1, 1, ra}, *kd = c->a.raster_color;
		s.tex_op = 1;				// Modulated: white texels times the raster colour
		s.alpha_func = 4;			// Discard where the alpha is not above zero
		s.alpha_ref = 0;
		draw_plain(c, s, tex, x0, y0, x0 + w, y0 + h, col, kd, raster_sum(c, env));
	}
	if (!placed)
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
