/*
 *  gl_values.cpp - Depths and stencil values as pixels, and the accumulation buffer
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
 *  The GPU module gives back colours only. A depth or stencil value is
 *  found by drawing: rectangles that pass the depth or stencil test where
 *  the value is on one side of a threshold, read back as colours, and the
 *  colours that were there put back afterwards. It takes 3 read-backs for
 *  stencil values and 24 for depths, which is slow and right; programs read
 *  these a pixel at a time (to find what is under the pointer).
 *
 *  The accumulation buffer is floats in memory here. One of the files that
 *  call the GPU.
 */

#include "gl_calls.h"
#include "gl_log.h"
#include "gl_pixel_names.h"

#include <cmath>

namespace gl {

// Two triangles over window pixels (x0, y0) to (x1, y1), y up, of one colour and depth
static void add_rect(const Context *c, std::vector<gpu::Vertex> &out, float x0, float y0, float x1, float y1, float z,
	const float *rgba)
{
	const float xs[6] = {x0, x1, x1, x0, x1, x0}, ys[6] = {y0, y0, y1, y0, y1, y1};
	gpu::Vertex v;
	memset(&v, 0, sizeof(v));
	v.z = z;
	v.inv_w = 1;
	v.r = rgba[0]; v.g = rgba[1]; v.b = rgba[2]; v.a = rgba[3];
	v.kr = v.kg = v.kb = 1;
	for (int i = 0; i < 6; i++) {
		v.x = xs[i];
		v.y = c->h - ys[i];
		out.push_back(v);
	}
}

// A state that writes colours and nothing else, whatever the guest has set
static gpu::State plain_state(const Context *c)
{
	gpu::State s;
	s.src_factor = gpu::BF_ONE;
	s.dst_factor = gpu::BF_ZERO;
	s.scissor = true;
	s.sx = 0; s.sy = 0; s.sw = (int16)c->w; s.sh = (int16)c->h;
	return s;
}

// Puts a whole picture, as gpu::Finish gave it, back into the target
static void restore_picture(Context *c, const std::vector<uint32> &pic)
{
	void *tex = gpu::TextureNew(c->w, c->h, &pic[0]);
	if (!tex)
		return;
	gpu::State s = plain_state(c);
	s.texture = tex;
	const float white[4] = {1, 1, 1, 1};
	// The picture's first row is the top one
	draw_texture_rect(c, s, 0, (float)c->h, (float)c->w, 0, 0, white, white);
	gpu::TextureDelete(tex);
}

// The stencil values or depths (0 to 1) of window pixels (x, y) to (x + w,
// y + h), y up, the bottom row first; 0 outside the window. False if there
// is nothing to read.
bool read_values(Context *c, int x, int y, int w, int h, bool stencil, std::vector<float> &values)
{
	values.assign((size_t)w * h, 0.0f);
	if (!c->target)
		return false;
	// The part inside the window
	const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
	const int x1 = x + w > c->w ? c->w : x + w, y1 = y + h > c->h ? c->h : y + h;
	if (x1 <= x0 || y1 <= y0)
		return true;
	const int iw = x1 - x0, ih = y1 - y0;
	std::vector<uint32> saved((size_t)c->w * c->h), pic((size_t)c->w * c->h);
	if (!gpu::Finish(c->target, &saved[0]))
		return false;
	const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
	std::vector<gpu::Vertex> v;

	if (stencil) {
		// A colour channel for each bit: red, green and blue in turn
		std::vector<uint32> bits((size_t)iw * ih, 0);
		for (int bit = 0; bit < 8; bit += 3) {
			gpu::State s = plain_state(c);
			v.clear();
			add_rect(c, v, (float)x0, (float)y0, (float)x1, (float)y1, 0, black);
			gpu::Draw(c->target, s, &v[0], 6);
			v.clear();
			add_rect(c, v, (float)x0, (float)y0, (float)x1, (float)y1, 0, white);
			for (int k = 0; k < 3 && bit + k < 8; k++) {
				s.color_mask_off = (uint8)(0xf & ~(1 << k));
				s.stencil_test = true;
				s.stencil_func = gpu::CMP_EQ;
				s.stencil_ref = s.stencil_mask = (uint8)(1 << (bit + k));
				s.stencil_write = 0;
				gpu::Draw(c->target, s, &v[0], 6);
			}
			if (!gpu::Finish(c->target, &pic[0]))
				break;
			for (int j = 0; j < ih; j++)
				for (int i = 0; i < iw; i++) {
					const uint32 p = pic[(size_t)(c->h - 1 - (y0 + j)) * c->w + x0 + i];
					uint32 &b = bits[(size_t)j * iw + i];
					if (p & 0x800000) b |= 1u << bit;
					if (p & 0x008000) b |= 2u << bit;
					if (p & 0x000080) b |= 4u << bit;
				}
		}
		for (int j = 0; j < ih; j++)
			for (int i = 0; i < iw; i++)
				values[(size_t)(y0 + j - y) * w + (x0 + i - x)] = (float)(bits[(size_t)j * iw + i] & 0xff);
	} else {
		// Halve each pixel's range 24 times: a white pixel where its depth is under the middle
		std::vector<float> lo((size_t)iw * ih, 0.0f), hi((size_t)iw * ih, 1.0f);
		for (int pass = 0; pass < 24; pass++) {
			gpu::State s = plain_state(c);
			v.clear();
			add_rect(c, v, (float)x0, (float)y0, (float)x1, (float)y1, 0, black);
			gpu::Draw(c->target, s, &v[0], 6);
			v.clear();
			for (int j = 0; j < ih; j++)
				for (int i = 0; i < iw; i++) {
					const size_t k = (size_t)j * iw + i;
					add_rect(c, v, (float)(x0 + i), (float)(y0 + j), (float)(x0 + i + 1), (float)(y0 + j + 1),
						(lo[k] + hi[k]) * 0.5f, white);
				}
			s.z_func = gpu::CMP_GT;
			gpu::Draw(c->target, s, &v[0], (int)v.size());
			if (!gpu::Finish(c->target, &pic[0]))
				break;
			for (int j = 0; j < ih; j++)
				for (int i = 0; i < iw; i++) {
					const size_t k = (size_t)j * iw + i;
					const float mid = (lo[k] + hi[k]) * 0.5f;
					if (pic[(size_t)(c->h - 1 - (y0 + j)) * c->w + x0 + i] & 0x8000)
						hi[k] = mid;
					else
						lo[k] = mid;
				}
		}
		for (int j = 0; j < ih; j++)
			for (int i = 0; i < iw; i++) {
				const size_t k = (size_t)j * iw + i;
				// The depth cut off to 24 bits; one of 1 never comes out under a middle
				values[(size_t)(y0 + j - y) * w + (x0 + i - x)] = hi[k] == 1.0f ? 1.0f : lo[k];
			}
	}
	restore_picture(c, saved);
	return true;
}

// glDrawPixels and glCopyPixels of stencil values or depths: w by h values,
// the bottom row first, from the raster position under glPixelZoom.
// Stencil values go into the stencil buffer under the scissor box, and
// nothing else applies: not glStencilMask either, in Apple's (OpenGL says
// it does). Depths make fragments that go the way of any fragment; their
// colour is opaque black in Apple's, where OpenGL says the raster colour.
void draw_values(Context *c, int w, int h, bool stencil, const float *values)
{
	const float zx = c->a.zoom[0], zy = c->a.zoom[1];
	if (!c->target || zx == 0 || zy == 0)
		return;
	const float px = zoom_start(c->a.raster_pos[0], zx), py = zoom_start(c->a.raster_pos[1], zy);
	gpu::State s;
	Env env;
	if (stencil) {
		set_scissor(c, s, false);
		s.src_factor = gpu::BF_ONE;
		s.dst_factor = gpu::BF_ZERO;
		s.color_mask_off = 0xf;
		s.stencil_test = true;
		s.stencil_func = gpu::CMP_ALWAYS;
		s.stencil_write = 0xff;
		s.stencil_fail = s.stencil_zfail = s.stencil_zpass = gpu::SO_REPLACE;
	} else {
		if (!make_state(c, s, env))
			return;
		set_scissor(c, s, false);
		s.texture = NULL;
		s.tex_op = 0;
		s.env1 = 0;
		s.texture1 = NULL;
	}
	const float col[4] = {0, 0, 0, 1};
	// Runs of one value along a row, gathered by value for stencil
	std::vector<gpu::Vertex> runs[256];
	std::vector<gpu::Vertex> &all = runs[0];
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; ) {
			const float v = values[(size_t)j * w + i];
			const int start = i;
			while (i < w && values[(size_t)j * w + i] == v)
				i++;
			add_rect(c, stencil ? runs[(int32)v & 0xff] : all, px + start * zx, py + j * zy, px + i * zx, py + (j + 1) * zy,
				stencil ? 0 : v, col);
		}
	if (!stencil) {
		if (!all.empty())
			gpu::Draw(c->target, s, &all[0], (int)all.size());
		return;
	}
	for (int v = 0; v < 256; v++)
		if (!runs[v].empty()) {
			s.stencil_ref = (uint8)v;
			gpu::Draw(c->target, s, &runs[v][0], (int)runs[v].size());
		}
}


// --- The accumulation buffer ---

// 16 bits a component, as Apple's has: signed, a colour of 1 is 32767 and
// one of -1 is -32767 (4.2.4). A sum or product past that is undefined in
// OpenGL and stays at the end here (Apple's wraps round). What
// glAccum(GL_RETURN) gives back is clamped from 0 to 1.

static bool accum_ready(Context *c)
{
	if (c->w <= 0 || c->h <= 0)
		return false;
	const size_t n = (size_t)c->w * c->h * 4;
	if (c->accum.size() != n)
		c->accum.assign(n, 0);
	return true;
}

// A value of the buffer: held at the ends of what 16 bits take
static inline int16 wrap16(double v)
{
	return v >= 32767.0 ? 32767 : v <= -32768.0 ? -32768 : (int16)floor(v + 0.5);
}

void accum_clear(Context *c)
{
	if (!c->format.accum || !accum_ready(c))
		return;
	int16 value[4];
	for (int k = 0; k < 4; k++)
		value[k] = wrap16(c->a.clear_accum[k] * 32767.0);
	for (size_t i = 0; i < c->accum.size(); i++)
		c->accum[i] = value[i & 3];
}

static uint32 on_ClearAccum(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++) {
		const float v = (float)a[i].d;
		c->a.clear_accum[i] = v < -1 ? -1 : v > 1 ? 1 : v;
	}
	return 0;
}

// glAccum (4.2.4). The buffer keeps the top row first, as the picture read
// back has it. Every operation keeps to the scissor box. An operation that
// is none is GL_INVALID_ENUM, and with no accumulation buffer every
// operation is GL_INVALID_OPERATION.
static uint32 on_Accum(Context *c, int, const Arg *a)
{
	const uint32 op = a[0].u;
	const double value = a[1].d;
	if (op < px::ACCUM || op > px::ADD) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!c->format.accum) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	if (!c->target || c->list_mode == GL_COMPILE || !accum_ready(c))
		return 0;
	std::vector<int16> &acc = c->accum;
	const size_t pixels = (size_t)c->w * c->h;
	gpu::State s;
	set_scissor(c, s, false);
	const int x0 = s.sx, y0 = s.sy, x1 = s.sx + s.sw, y1 = s.sy + s.sh;		// In the target's rows, top first
	std::vector<uint32> &pic = c->pixels;
	if (op == px::ACCUM || op == px::LOAD) {
		pic.resize(pixels);
		if (!gpu::Finish(c->target, &pic[0]))
			return 0;
	}
	if (op == px::RETURN)
		pic.assign(pixels, 0);
	const int16 add = wrap16(value * 32767.0);
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			const size_t i = (size_t)y * c->w + x;
			int16 *p = &acc[i * 4];
			switch (op) {
			case px::ADD:
				for (int k = 0; k < 4; k++)
					p[k] = wrap16((double)p[k] + add);
				break;
			case px::MULT:
				for (int k = 0; k < 4; k++)
					p[k] = wrap16(p[k] * value);
				break;
			case px::ACCUM: case px::LOAD: {
				const uint32 px8 = pic[i];
				const uint32 in[4] = {(px8 >> 16) & 255, (px8 >> 8) & 255, px8 & 255, c->format.alpha ? px8 >> 24 : 255};
				for (int k = 0; k < 4; k++) {
					const double v = in[k] * (32767.0 / 255.0) * value;
					p[k] = wrap16(op == px::LOAD ? v : p[k] + v);
				}
				break;
			}
			case px::RETURN: {
				// Clamped from 0 to 1
				uint32 out[4];
				for (int k = 0; k < 4; k++) {
					const double v = p[k] * value * (255.0 / 32767.0);
					out[k] = v <= 0 ? 0 : v >= 255 ? 255 : (uint32)(v + 0.5);
				}
				pic[i] = out[3] << 24 | out[0] << 16 | out[1] << 8 | out[2];
				break;
			}
			}
		}
	if (op == px::RETURN) {
		// Into the colour buffer under the scissor box and the colour mask; no test applies
		void *tex = gpu::TextureNew(c->w, c->h, &pic[0]);
		if (!tex)
			return 0;
		s.src_factor = gpu::BF_ONE;
		s.dst_factor = gpu::BF_ZERO;
		s.color_mask_off = (uint8)((c->a.color_mask[0] ? 0 : 1) | (c->a.color_mask[1] ? 0 : 2) | (c->a.color_mask[2] ? 0 : 4)
			| (c->a.color_mask[3] && c->format.alpha ? 0 : 8));
		s.texture = tex;
		const float white[4] = {1, 1, 1, 1};
		draw_texture_rect(c, s, 0, (float)c->h, (float)c->w, 0, 0, white, white);
		gpu::TextureDelete(tex);
	}
	return 0;
}


// --- Polygon stipple ---

// Makes a state stipple the polygons in 'out', if GL_POLYGON_STIPPLE is on.
// The pattern is a 32 by 32 texture on unit 1, repeated over the window:
// transparent where a bit is clear, and those fragments fail an alpha test.
// So it needs a GPU with two units and a program that leaves unit 1
// alone, and a fragment whose own alpha is 0 is not drawn either, unless
// the program has an alpha test of its own (which then decides).
void stipple_polygons(Context *c, gpu::State &s, std::vector<gpu::Vertex> &out)
{
	if (!c->a.polygon_stipple || !c->a.stipple_set)
		return;
	if (s.env1 != 0 || gpu::TextureUnits() < 2) {
		Missing("polygon stipple with two texture units in use");
		return;
	}
	uint32 sum = 1;
	for (int i = 0; i < 128; i++)
		sum = sum * 31 + c->a.stipple[i];
	if (!c->stipple_texture || c->stipple_sum != sum) {
		uint32 image[32 * 32];
		for (int y = 0; y < 32; y++)
			for (int x = 0; x < 32; x++)
				image[y * 32 + x] = (c->a.stipple[4 * y + x / 8] >> (7 - x % 8)) & 1 ? 0xffffffffu : 0x00ffffffu;
		if (!c->stipple_texture)
			c->stipple_texture = gpu::TextureNew(32, 32, image);
		else
			gpu::TextureUpdate(c->stipple_texture, 32, 32, image);
		c->stipple_sum = sum;
	}
	if (!c->stipple_texture)
		return;
	s.env1 = 1;						// Modulate: the alpha becomes 0 where the bit is clear
	s.texture1 = c->stipple_texture;
	s.filter1 = false;
	s.sample1 = gpu::SAMPLE_GIVEN;	// Nearest, repeating
	s.max_level1 = 0;
	if (s.alpha_func == 0) {
		s.alpha_func = gpu::CMP_GT;
		s.alpha_ref = 0;
	}
	for (size_t i = 0; i < out.size(); i++) {
		out[i].u1 = out[i].x * (1.0f / 32);
		out[i].v1 = ((float)c->h - out[i].y) * (1.0f / 32);
		out[i].g1 = 1;
	}
}

const CallEntry values_calls[] = {
	{F_glAccum, on_Accum},
	{F_glClearAccum, on_ClearAccum},
	{-1, NULL}
};

}	// namespace gl
