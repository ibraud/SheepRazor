/*
 *  rave_soft.cpp - The RAVE engine's own rasteriser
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
 *  Draws where the host has no GPU that SDL can drive, or is told not to
 *  use it. One triangle at a time, every pixel of its bounding box tested
 *  against three edge functions, in single precision throughout.
 *
 *  tests/rave pins every pixel this draws. An expression written another
 *  way can round another way: change the arithmetic only on purpose, and
 *  say so with the new baseline.
 */

#include "sysdeps.h"
#include "rave_soft.h"

#include <math.h>

namespace rave {

namespace {

using namespace rave_gpu;			// The names of State's values

inline float clamp01(float v)
{
	return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline uint32 pack_color(float a, float r, float g, float b)
{
	return ((uint32)(clamp01(a) * 255.0f + 0.5f) << 24) | ((uint32)(clamp01(r) * 255.0f + 0.5f) << 16)
		| ((uint32)(clamp01(g) * 255.0f + 0.5f) << 8) | (uint32)(clamp01(b) * 255.0f + 0.5f);
}

struct Color {
	float a, r, g, b;
};

inline Color unpack_color(uint32 p)
{
	Color c;
	c.a = (p >> 24) * (1.0f / 255.0f); c.r = ((p >> 16) & 255) * (1.0f / 255.0f);
	c.g = ((p >> 8) & 255) * (1.0f / 255.0f); c.b = (p & 255) * (1.0f / 255.0f);
	return c;
}

inline bool z_passes(uint32 func, float z_new, float z_old)
{
	switch (func) {
	case CMP_LT: return z_new < z_old;
	case CMP_EQ: return z_new == z_old;
	case CMP_LE: return z_new <= z_old;
	case CMP_GT: return z_new > z_old;
	case CMP_NE: return z_new != z_old;
	case CMP_GE: return z_new >= z_old;
	case CMP_NEVER: return false;
	default: return true;
	}
}

// As z_passes(), but a function of 7 or more always passes
inline bool alpha_passes(uint32 func, float a, float ref)
{
	switch (func) {
	case CMP_LT: return a < ref;
	case CMP_EQ: return a == ref;
	case CMP_LE: return a <= ref;
	case CMP_GT: return a > ref;
	case CMP_NE: return a != ref;
	case CMP_GE: return a >= ref;
	default: return true;
	}
}

// What one channel is multiplied by when blending: s and d are that
// channel of the source and of what is there already
inline float blend_factor(uint8 f, float s, float sa, float d, float da, bool alpha)
{
	switch (f) {
	case BF_ZERO: return 0.0f;
	case BF_SRC_COLOR: return s;
	case BF_ONE_MINUS_SRC_COLOR: return 1.0f - s;
	case BF_DST_COLOR: return d;
	case BF_ONE_MINUS_DST_COLOR: return 1.0f - d;
	case BF_SRC_ALPHA: return sa;
	case BF_ONE_MINUS_SRC_ALPHA: return 1.0f - sa;
	case BF_DST_ALPHA: return da;
	case BF_ONE_MINUS_DST_ALPHA: return 1.0f - da;
	case BF_SRC_ALPHA_SATURATE: return alpha ? 1.0f : fminf(sa, 1.0f - da);
	default: return 1.0f;
	}
}

inline Color texel(const Picture *t, int x, int y)
{
	// Coordinates repeat
	x %= t->w; if (x < 0) x += t->w;
	y %= t->h; if (y < 0) y += t->h;
	return unpack_color(t->argb[y * t->w + x]);
}

// The texture's colour at (u, v), each 0 to 1 across it: the nearest
// texel, or with 'filter' the four around the point, weighted
Color sample(const Picture *t, float u, float v, bool filter)
{
	const float fx = u * t->w, fy = v * t->h;
	if (!filter)
		return texel(t, (int)floorf(fx), (int)floorf(fy));
	const float px = fx - 0.5f, py = fy - 0.5f;
	const int x0 = (int)floorf(px), y0 = (int)floorf(py);
	const float tx = px - x0, ty = py - y0;
	const Color c0 = texel(t, x0, y0), c1 = texel(t, x0 + 1, y0), c2 = texel(t, x0, y0 + 1), c3 = texel(t, x0 + 1, y0 + 1);
	Color o;
	o.a = (c0.a * (1 - tx) + c1.a * tx) * (1 - ty) + (c2.a * (1 - tx) + c3.a * tx) * ty;
	o.r = (c0.r * (1 - tx) + c1.r * tx) * (1 - ty) + (c2.r * (1 - tx) + c3.r * tx) * ty;
	o.g = (c0.g * (1 - tx) + c1.g * tx) * (1 - ty) + (c2.g * (1 - tx) + c3.g * tx) * ty;
	o.b = (c0.b * (1 - tx) + c1.b * tx) * (1 - ty) + (c2.b * (1 - tx) + c3.b * tx) * ty;
	return o;
}

// A triangle's corners, counter-clockwise on screen
struct Corners {
	const Vertex &v0, &v1, &v2;

	Corners(const Vertex &v0, const Vertex &v1, const Vertex &v2) : v0(v0), v1(v1), v2(v2) {}

	// The texture's colour at a point, put together with the corners'
	// colours as tex_op says. w0 to w2 are the point's weights for the
	// corners: each is 0 on the edge opposite its corner and 1 at the
	// corner. Scales alpha by the texture's unless the texture is a decal.
	inline Color textured(float w0, float w1, float w2, const Picture *tex, uint32 tex_op, bool filter, float inv_w, float &a) const
	{
		const float w = inv_w != 0.0f ? 1.0f / inv_w : 0.0f;
		Color t = sample(tex, (w0 * v0.u + w1 * v1.u + w2 * v2.u) * w, (w0 * v0.v + w1 * v1.v + w2 * v2.v) * w, filter);
		if (tex_op & TEXOP_DECAL) {
			t.r = t.a * t.r + (1 - t.a) * (w0 * v0.r + w1 * v1.r + w2 * v2.r);
			t.g = t.a * t.g + (1 - t.a) * (w0 * v0.g + w1 * v1.g + w2 * v2.g);
			t.b = t.a * t.b + (1 - t.a) * (w0 * v0.b + w1 * v1.b + w2 * v2.b);
		} else
			a *= t.a;
		if (tex_op & TEXOP_MODULATE) {
			t.r *= w0 * v0.kr + w1 * v1.kr + w2 * v2.kr;
			t.g *= w0 * v0.kg + w1 * v1.kg + w2 * v2.kg;
			t.b *= w0 * v0.kb + w1 * v1.kb + w2 * v2.kb;
		}
		if (tex_op & TEXOP_HIGHLIGHT) {
			t.r += w0 * v0.sr + w1 * v1.sr + w2 * v2.sr;
			t.g += w0 * v0.sg + w1 * v1.sg + w2 * v2.sg;
			t.b += w0 * v0.sb + w1 * v1.sb + w2 * v2.sb;
		}
		return t;
	}
};

// OpenGL's blending of a colour with the pixel that is there
inline void blend_gl(uint8 sf, uint8 df, uint32 there, float &a, float &r, float &g, float &b)
{
	const Color d = unpack_color(there);
	const float sa = clamp01(a);
	r = r * blend_factor(sf, r, sa, d.r, d.a, false) + d.r * blend_factor(df, r, sa, d.r, d.a, false);
	g = g * blend_factor(sf, g, sa, d.g, d.a, false) + d.g * blend_factor(df, g, sa, d.g, d.a, false);
	b = b * blend_factor(sf, b, sa, d.b, d.a, false) + d.b * blend_factor(df, b, sa, d.b, d.a, false);
	a = sa * blend_factor(sf, sa, sa, d.a, d.a, true) + d.a * blend_factor(df, sa, sa, d.a, d.a, true);
}

// RAVE's: the colour over the pixel, by its alpha. 'premultiplied' colours
// already hold theirs.
inline void blend_rave(bool premultiplied, uint32 there, float &a, float &r, float &g, float &b)
{
	const Color d = unpack_color(there);
	const float sa = clamp01(a), k = premultiplied ? 1.0f : sa;
	r = k * r + (1 - sa) * d.r; g = k * g + (1 - sa) * d.g; b = k * b + (1 - sa) * d.b;
	a = 1 - (1 - sa) * (1 - d.a);
}

class SoftRenderer : public Renderer {
public:
	SoftRenderer(int w, int h, uint32 *pixels, const uint8 *clip)
		: w(w), h(h), color(pixels), clip(clip), depth(w * h, INFINITY) {}

	void Triangle(const State &state, const Vertex &v0, const Vertex &v1, const Vertex &v2);
	void Bitmap(const Picture &picture, int x, int y);
	void ClearColor(const float *argb);
	void ClearDepth() { depth.assign(depth.size(), INFINITY); }
	void Discard() {}				// Every triangle is in the picture already
	bool Finish() { return true; }

private:
	const int w, h;
	uint32 *const color;
	const uint8 *const clip;
	std::vector<float> depth;
};

void SoftRenderer::ClearColor(const float *argb)
{
	const uint32 bg = pack_color(argb[0], argb[1], argb[2], argb[3]);
	for (int i = 0; i < w * h; i++)
		color[i] = bg;
}

void SoftRenderer::Bitmap(const Picture &t, int bx, int by)
{
	for (int y = 0; y < t.h; y++)
		for (int x = 0; x < t.w; x++) {
			const int cx = bx + x, cy = by + y;
			if (cx < 0 || cy < 0 || cx >= w || cy >= h)
				continue;
			const uint32 p = t.argb[y * t.w + x];
			if ((p >> 24) >= 128)
				color[cy * w + cx] = p;
		}
}

void SoftRenderer::Triangle(const State &s, const Vertex &v0, const Vertex &v1in, const Vertex &v2in)
{
	// Counter-clockwise on screen, so that the edge functions are positive inside
	float area = (v1in.x - v0.x) * (v2in.y - v0.y) - (v2in.x - v0.x) * (v1in.y - v0.y);
	if (area == 0.0f || area != area)
		return;
	const Vertex &v1 = area > 0 ? v1in : v2in;
	const Vertex &v2 = area > 0 ? v2in : v1in;
	if (area < 0)
		area = -area;

	float min_x = fminf(v0.x, fminf(v1.x, v2.x)), max_x = fmaxf(v0.x, fmaxf(v1.x, v2.x));
	float min_y = fminf(v0.y, fminf(v1.y, v2.y)), max_y = fmaxf(v0.y, fmaxf(v1.y, v2.y));
	if (!(max_x >= 0 && max_y >= 0 && min_x < w && min_y < h))
		return;
	const int x_lo = min_x < 0 ? 0 : (int)floorf(min_x), x_hi = max_x >= w ? w - 1 : (int)ceilf(max_x);
	const int y_lo = min_y < 0 ? 0 : (int)floorf(min_y), y_hi = max_y >= h ? h - 1 : (int)ceilf(max_y);

	// Edge functions, each zero along one edge. A pixel exactly on an edge
	// belongs to the triangle only if the edge is a top or a left one.
	const float a0 = v1.y - v2.y, b0 = v2.x - v1.x;
	const float a1 = v2.y - v0.y, b1 = v0.x - v2.x;
	const float a2 = v0.y - v1.y, b2 = v1.x - v0.x;
	const float bias0 = (a0 < 0 || (a0 == 0 && b0 < 0)) ? 0.0f : -1e-6f;
	const float bias1 = (a1 < 0 || (a1 == 0 && b1 < 0)) ? 0.0f : -1e-6f;
	const float bias2 = (a2 < 0 || (a2 == 0 && b2 < 0)) ? 0.0f : -1e-6f;
	const float inv_area = 1.0f / area;

	const uint32 z_func = s.z_func;
	const bool z_test = z_func != CMP_NONE && z_func != CMP_ALWAYS;
	const bool z_write = z_func != CMP_NONE && s.z_write;
	const bool persp_z = s.persp_z;
	const uint32 alpha_func = s.alpha_func;
	const float alpha_ref = s.alpha_ref;
	const Picture *tex = (const Picture *)s.texture;
	const uint32 tex_op = s.tex_op;
	const bool filter = s.filter;
	const uint8 sf = s.src_factor, df = s.dst_factor;
	const bool gl_blend = sf != BF_RAVE && df != BF_RAVE;
	const bool gl_blend_on = gl_blend && !(sf == BF_ONE && df == BF_ZERO);
	const bool premultiplied = s.blend == BLEND_PREMULTIPLY;
	const bool may_blend = v0.a < 0.999f || v1.a < 0.999f || v2.a < 0.999f || (tex && tex->has_alpha);
	const uint32 mask_off = s.color_mask_off;
	const uint32 keep = ((mask_off & 1) ? 0x00ff0000 : 0) | ((mask_off & 2) ? 0x0000ff00 : 0) | ((mask_off & 4) ? 0x000000ff : 0);

	const Corners corners(v0, v1, v2);
	for (int y = y_lo; y <= y_hi; y++) {
		const float py = y + 0.5f;
		uint32 *crow = &color[y * w];
		float *zrow = &depth[y * w];
		for (int x = x_lo; x <= x_hi; x++) {
			const float px = x + 0.5f;
			float w0 = a0 * (px - v1.x) + b0 * (py - v1.y);
			float w1 = a1 * (px - v2.x) + b1 * (py - v2.y);
			float w2 = a2 * (px - v0.x) + b2 * (py - v0.y);
			if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0)
				continue;
			if (clip && !clip[y * w + x])
				continue;
			w0 *= inv_area; w1 *= inv_area; w2 *= inv_area;

			const float inv_w = w0 * v0.inv_w + w1 * v1.inv_w + w2 * v2.inv_w;
			const float z = persp_z ? -inv_w : w0 * v0.z + w1 * v1.z + w2 * v2.z;
			if (z_test && !z_passes(z_func, z, zrow[x]))
				continue;

			float a = w0 * v0.a + w1 * v1.a + w2 * v2.a;
			float r, g, b;
			if (tex) {
				const Color t = corners.textured(w0, w1, w2, tex, tex_op, filter, inv_w, a);
				r = t.r; g = t.g; b = t.b;
			} else {
				r = w0 * v0.r + w1 * v1.r + w2 * v2.r;
				g = w0 * v0.g + w1 * v1.g + w2 * v2.g;
				b = w0 * v0.b + w1 * v1.b + w2 * v2.b;
			}

			if (alpha_func && !alpha_passes(alpha_func, a, alpha_ref))
				continue;

			if (gl_blend_on)
				blend_gl(sf, df, crow[x], a, r, g, b);
			else if (!gl_blend && may_blend && a < 0.999f)
				blend_rave(premultiplied, crow[x], a, r, g, b);
			const uint32 p = pack_color(a, r, g, b);
			crow[x] = keep ? (p & ~keep) | (crow[x] & keep) : p;
			if (z_write)
				zrow[x] = z;
		}
	}
}

}	// namespace

Renderer *NewSoftRenderer(int w, int h, uint32 *pixels, const uint8 *clip)
{
	return new SoftRenderer(w, h, pixels, clip);
}

}
