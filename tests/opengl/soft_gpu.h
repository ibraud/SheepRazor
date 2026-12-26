// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// A small software GPU for the tests: gpu.h's calls, drawn on the CPU as
// tools/gpu/shaders/rave.frag.hlsl draws them, so that the state machine's
// pictures can be read back without a GPU. Triangles cover the pixels
// whose centres are inside them (top and left edges count); textures are
// sampled at level 0, 3D textures too. Include it once, in the test's own file.
#ifndef SOFT_GPU_H
#define SOFT_GPU_H

#include "../../SheepRazor/src/gpu/gpu.h"

#include <math.h>
#include <vector>

namespace soft_gpu {

struct Texture {
	int w, h;
	std::vector<std::vector<uint32> > levels;
	int d;							// A 3D texture's depth; 0 for a 2D texture
};

struct Target {
	int w, h;
	bool stencil;
	std::vector<uint32> color;		// 0xAARRGGBB, top row first
	std::vector<float> depth;
	std::vector<uint8> sten;
	Target *zs;						// Whose depth and sten are used: this one, or the target it is another colour buffer of
};

static int units = 2;

static inline float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

static inline bool compare(uint32 f, float a, float b)
{
	switch (f) {
	case gpu::CMP_LT: return a < b;
	case gpu::CMP_EQ: return a == b;
	case gpu::CMP_LE: return a <= b;
	case gpu::CMP_GT: return a > b;
	case gpu::CMP_NE: return a != b;
	case gpu::CMP_GE: return a >= b;
	case gpu::CMP_NEVER: return false;
	}
	return true;
}

// The level a 2D texture is sampled at. Nothing here works out a level of
// detail: it is taken as 0, which the sampler's range then moves (OpenGL
// 1.2's base level and GL_TEXTURE_MIN_LOD reach the GPU as that range).
static int level_for(const Texture *t, uint8 bits, int max_level, float min_lod, float max_lod)
{
	if (!(bits & (gpu::SAMPLE_MIP_NEAREST | gpu::SAMPLE_MIP_LINEAR)))
		return 0;
	if (max_lod > (float)max_level)
		max_lod = (float)max_level;
	float lod = min_lod > 0 ? min_lod : 0;
	if (lod > max_lod)
		lod = max_lod > 0 ? max_lod : 0;
	int level = (int)(lod + 0.5f);
	if (level >= (int)t->levels.size())
		level = (int)t->levels.size() - 1;
	return level;
}

static void texel(const Texture *t, int level, int x, int y, bool clamp_s, bool clamp_t, float *out)
{
	const int w = (t->w >> level) ? (t->w >> level) : 1, h = (t->h >> level) ? (t->h >> level) : 1;
	x = clamp_s ? (x < 0 ? 0 : x >= w ? w - 1 : x) : ((x % w) + w) % w;
	y = clamp_t ? (y < 0 ? 0 : y >= h ? h - 1 : y) : ((y % h) + h) % h;
	const uint32 p = t->levels[level][y * w + x];
	out[0] = ((p >> 16) & 255) / 255.0f;
	out[1] = ((p >> 8) & 255) / 255.0f;
	out[2] = (p & 255) / 255.0f;
	out[3] = (p >> 24) / 255.0f;
}

static void sample(const Texture *t, float u, float v, bool linear, uint8 bits, float *out, int level = 0)
{
	const bool cs = bits & gpu::SAMPLE_CLAMP_S, ct = bits & gpu::SAMPLE_CLAMP_T;
	const int w = (t->w >> level) ? (t->w >> level) : 1, h = (t->h >> level) ? (t->h >> level) : 1;
	if (!linear) {
		texel(t, level, (int)floorf(u * w), (int)floorf(v * h), cs, ct, out);
		return;
	}
	const float fx = u * w - 0.5f, fy = v * h - 0.5f;
	const int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	const float ax = fx - x0, ay = fy - y0;
	float a[4], b[4], c[4], d[4];
	texel(t, level, x0, y0, cs, ct, a);
	texel(t, level, x0 + 1, y0, cs, ct, b);
	texel(t, level, x0, y0 + 1, cs, ct, c);
	texel(t, level, x0 + 1, y0 + 1, cs, ct, d);
	for (int i = 0; i < 4; i++)
		out[i] = (a[i] * (1 - ax) + b[i] * ax) * (1 - ay) + (c[i] * (1 - ax) + d[i] * ax) * ay;
}

// A 3D texture's texel and sample: as the 2D ones, with r for the third axis
static void texel3(const Texture *t, int x, int y, int z, uint8 bits, float *out)
{
	const int w = t->w, h = t->h, d = t->d;
	x = (bits & gpu::SAMPLE_CLAMP_S) ? (x < 0 ? 0 : x >= w ? w - 1 : x) : ((x % w) + w) % w;
	y = (bits & gpu::SAMPLE_CLAMP_T) ? (y < 0 ? 0 : y >= h ? h - 1 : y) : ((y % h) + h) % h;
	z = (bits & gpu::SAMPLE_CLAMP_R) ? (z < 0 ? 0 : z >= d ? d - 1 : z) : ((z % d) + d) % d;
	const uint32 p = t->levels[0][((size_t)z * h + y) * w + x];
	out[0] = ((p >> 16) & 255) / 255.0f;
	out[1] = ((p >> 8) & 255) / 255.0f;
	out[2] = (p & 255) / 255.0f;
	out[3] = (p >> 24) / 255.0f;
}

static void sample3(const Texture *t, float u, float v, float r, bool linear, uint8 bits, float *out)
{
	if (!linear) {
		texel3(t, (int)floorf(u * t->w), (int)floorf(v * t->h), (int)floorf(r * t->d), bits, out);
		return;
	}
	const float fx = u * t->w - 0.5f, fy = v * t->h - 0.5f, fz = r * t->d - 0.5f;
	const int x0 = (int)floorf(fx), y0 = (int)floorf(fy), z0 = (int)floorf(fz);
	const float ax = fx - x0, ay = fy - y0, az = fz - z0;
	for (int i = 0; i < 4; i++)
		out[i] = 0;
	for (int k = 0; k < 8; k++) {
		float c[4];
		texel3(t, x0 + (k & 1), y0 + ((k >> 1) & 1), z0 + (k >> 2), bits, c);
		const float wgt = ((k & 1) ? ax : 1 - ax) * ((k & 2) ? ay : 1 - ay) * ((k & 4) ? az : 1 - az);
		for (int i = 0; i < 4; i++)
			out[i] += c[i] * wgt;
	}
}

// A unit's texture sampled by hand (gpu_draw.h's HAND_ bits), as the
// shader's hand_texel() and hand_level() do it. Nothing here works out a
// level of detail: it is 0, counted from the base level, which the range
// it is kept in then moves (see level_for).
struct Hand {
	uint8 bits;
	int w, h;				// The base level's size
	const float *border;
	bool clamp_s, clamp_t;
	int base;				// The level of the texture that is the base level
	int level;				// The level sampled, counted from the base level
	int d;					// A 3D texture's depth at the base level
	bool clamp_r;
};

static void unpack(uint32 p, float *out)
{
	out[0] = ((p >> 16) & 255) / 255.0f;
	out[1] = ((p >> 8) & 255) / 255.0f;
	out[2] = (p & 255) / 255.0f;
	out[3] = (p >> 24) / 255.0f;
}

static inline int level_size(int n, int level) { return (n >> level) > 1 ? n >> level : 1; }

// The level a unit sampled by hand draws: 0, kept in the range, which like
// max_level is in the texture's own level numbers
static int hand_level(uint8 sample, int base, int max_level, float min_lod, float max_lod)
{
	if (!(sample & (gpu::SAMPLE_MIP_NEAREST | gpu::SAMPLE_MIP_LINEAR)))
		return 0;
	const int top = max_level > base ? max_level - base : 0;
	float lod = min_lod - base > 0 ? min_lod - base : 0;
	if (lod > max_lod - base)
		lod = max_lod - base > 0 ? max_lod - base : 0;
	const int level = (int)(lod + 0.5f);
	return level > top ? top : level;
}

static void hand_texel(const Texture *t, const Hand &h, int x, int y, float *out)
{
	const int w = level_size(h.w, h.level), ht = level_size(h.h, h.level);
	if (!h.clamp_s)
		x = ((x % w) + w) % w;
	else if (!(h.bits & gpu::HAND_BORDER_S))
		x = x < 0 ? 0 : x >= w ? w - 1 : x;
	if (h.bits & gpu::HAND_1D)
		y = 0;
	else if (!h.clamp_t)
		y = ((y % ht) + ht) % ht;
	else if (!(h.bits & gpu::HAND_BORDER_T))
		y = y < 0 ? 0 : y >= ht ? ht - 1 : y;
	if (h.bits & gpu::HAND_TEXELS) {
		// The texture is the image of the levels with their borders, the base level first
		const int ax = gpu::hand_atlas_x(h.w, h.level) + 1 + (x < -1 ? -1 : x > w ? w : x);
		const int ay = (h.bits & gpu::HAND_1D) ? 0 : 1 + (y < -1 ? -1 : y > ht ? ht : y);
		unpack(t->levels[0][ay * t->w + ax], out);
	} else if (x < 0 || x >= w || y < 0 || y >= ht)
		memcpy(out, h.border, 4 * sizeof(float));
	else
		unpack(t->levels[h.base + h.level][y * level_size(t->w, h.base + h.level) + x], out);
}

static void hand_sample(const Texture *t, const Hand &h, float u, float v, bool linear, float *out)
{
	if (h.clamp_s)
		u = clamp01(u);
	if (h.clamp_t)
		v = clamp01(v);
	const int w = level_size(h.w, h.level), ht = level_size(h.h, h.level);
	const float x = u * w, y = v * ht;
	if (!linear) {
		int i = (int)floorf(x), j = (int)floorf(y);
		if (h.clamp_s && i > w - 1) i = w - 1;
		if (h.clamp_t && j > ht - 1) j = ht - 1;
		hand_texel(t, h, i, j, out);
		return;
	}
	const int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f);
	const float ax = x - 0.5f - x0, ay = (h.bits & gpu::HAND_1D) ? 0 : y - 0.5f - y0;
	float a[4], b[4], c[4], d[4];
	hand_texel(t, h, x0, y0, a);
	hand_texel(t, h, x0 + 1, y0, b);
	hand_texel(t, h, x0, y0 + 1, c);
	hand_texel(t, h, x0 + 1, y0 + 1, d);
	for (int i = 0; i < 4; i++)
		out[i] = (a[i] * (1 - ax) + b[i] * ax) * (1 - ay) + (c[i] * (1 - ax) + d[i] * ax) * ay;
}

// The same for a 3D texture, as the shader's hand_texel3() and hand_level3()
static void hand_texel3(const Texture *t, const Hand &h, int x, int y, int z, float *out)
{
	const int n[3] = {level_size(h.w, h.level), level_size(h.h, h.level), level_size(h.d, h.level)};
	int p[3] = {x, y, z};
	const bool clamp[3] = {h.clamp_s, h.clamp_t, h.clamp_r};
	const uint8 border[3] = {gpu::HAND_BORDER_S, gpu::HAND_BORDER_T, gpu::HAND_BORDER_R};
	bool outside = false;
	for (int k = 0; k < 3; k++) {
		if (!clamp[k])
			p[k] = ((p[k] % n[k]) + n[k]) % n[k];
		else if (!(h.bits & border[k]))
			p[k] = p[k] < 0 ? 0 : p[k] >= n[k] ? n[k] - 1 : p[k];
		else
			p[k] = p[k] < -1 ? -1 : p[k] > n[k] ? n[k] : p[k];
		outside = outside || p[k] < 0 || p[k] >= n[k];
	}
	if (h.bits & gpu::HAND_TEXELS)
		unpack(t->levels[0][((size_t)(p[2] + 1) * t->h + p[1] + 1) * t->w + gpu::hand_atlas_x(h.w, h.level) + 1 + p[0]], out);
	else if (outside)
		memcpy(out, h.border, 4 * sizeof(float));
	else
		unpack(t->levels[h.level][((size_t)p[2] * n[1] + p[1]) * n[0] + p[0]], out);
}

static void hand_sample3(const Texture *t, const Hand &h, float u, float v, float r, bool linear, float *out)
{
	const int n[3] = {level_size(h.w, h.level), level_size(h.h, h.level), level_size(h.d, h.level)};
	const bool clamp[3] = {h.clamp_s, h.clamp_t, h.clamp_r};
	float at[3] = {u, v, r};
	for (int k = 0; k < 3; k++)
		at[k] = (clamp[k] ? clamp01(at[k]) : at[k]) * n[k];
	if (!linear) {
		int p[3];
		for (int k = 0; k < 3; k++) {
			p[k] = (int)floorf(at[k]);
			if (clamp[k] && p[k] > n[k] - 1)
				p[k] = n[k] - 1;
		}
		hand_texel3(t, h, p[0], p[1], p[2], out);
		return;
	}
	int p0[3];
	float part[3];
	for (int k = 0; k < 3; k++) {
		p0[k] = (int)floorf(at[k] - 0.5f);
		part[k] = at[k] - 0.5f - p0[k];
	}
	for (int i = 0; i < 4; i++)
		out[i] = 0;
	for (int corner = 0; corner < 8; corner++) {
		float c[4];
		hand_texel3(t, h, p0[0] + (corner & 1), p0[1] + ((corner >> 1) & 1), p0[2] + (corner >> 2), c);
		const float wgt = ((corner & 1) ? part[0] : 1 - part[0]) * ((corner & 2) ? part[1] : 1 - part[1])
			* ((corner & 4) ? part[2] : 1 - part[2]);
		for (int i = 0; i < 4; i++)
			out[i] += c[i] * wgt;
	}
}

// How unit 0 or unit 1 is sampled by hand
static Hand hand_of(const gpu::State &s, int unit)
{
	if (unit == 0)
		return Hand{s.hand, s.tex_w, s.tex_h, s.border_color, (s.sample & gpu::SAMPLE_CLAMP_S) != 0, (s.sample & gpu::SAMPLE_CLAMP_T) != 0,
			s.hand_base, hand_level(s.sample, s.hand_base, s.max_level, s.min_lod, s.max_lod), s.tex_d,
			(s.sample & gpu::SAMPLE_CLAMP_R) != 0};
	return Hand{s.hand1, s.tex_w1, s.tex_h1, s.border_color1, (s.sample1 & gpu::SAMPLE_CLAMP_S) != 0,
		(s.sample1 & gpu::SAMPLE_CLAMP_T) != 0, s.hand_base1, hand_level(s.sample1, s.hand_base1, s.max_level1, s.min_lod1, s.max_lod1),
		s.tex_d1, (s.sample1 & gpu::SAMPLE_CLAMP_R) != 0};
}

static void factor(uint8 f, const float *src, const float *dst, const float *constant, float *out)
{
	float v[4] = {0, 0, 0, 0};
	switch (f) {
	case gpu::BF_ONE: v[0] = v[1] = v[2] = v[3] = 1; break;
	case gpu::BF_SRC_COLOR: for (int i = 0; i < 4; i++) v[i] = src[i]; break;
	case gpu::BF_ONE_MINUS_SRC_COLOR: for (int i = 0; i < 4; i++) v[i] = 1 - src[i]; break;
	case gpu::BF_DST_COLOR: for (int i = 0; i < 4; i++) v[i] = dst[i]; break;
	case gpu::BF_ONE_MINUS_DST_COLOR: for (int i = 0; i < 4; i++) v[i] = 1 - dst[i]; break;
	case gpu::BF_SRC_ALPHA: v[0] = v[1] = v[2] = v[3] = src[3]; break;
	case gpu::BF_ONE_MINUS_SRC_ALPHA: v[0] = v[1] = v[2] = v[3] = 1 - src[3]; break;
	case gpu::BF_DST_ALPHA: v[0] = v[1] = v[2] = v[3] = dst[3]; break;
	case gpu::BF_ONE_MINUS_DST_ALPHA: v[0] = v[1] = v[2] = v[3] = 1 - dst[3]; break;
	case gpu::BF_CONSTANT: for (int i = 0; i < 4; i++) v[i] = constant[i]; break;
	case gpu::BF_ONE_MINUS_CONSTANT: for (int i = 0; i < 4; i++) v[i] = 1 - constant[i]; break;
	case gpu::BF_SRC_ALPHA_SATURATE: { const float m = src[3] < 1 - dst[3] ? src[3] : 1 - dst[3]; v[0] = v[1] = v[2] = m; v[3] = 1; break; }
	}
	for (int i = 0; i < 4; i++)
		out[i] = v[i];
}

static uint8 stencil_result(uint8 op, uint8 old, uint8 ref)
{
	switch (op) {
	case gpu::SO_ZERO: return 0;
	case gpu::SO_REPLACE: return ref;
	case gpu::SO_INCR: return old == 255 ? 255 : old + 1;
	case gpu::SO_DECR: return old == 0 ? 0 : old - 1;
	case gpu::SO_INVERT: return ~old;
	}
	return old;
}

// Coverage, as the shader's disc_cover(), edges_cover() and coverage() have it
static float disc_cover(float px, float py, float r)
{
	float sum = 0;
	for (int k = 0; k < 32; k++) {
		const float x = px - 0.5f + (k + 0.5f) / 32, h2 = r * r - x * x;
		if (h2 > 0) {
			const float h = sqrtf(h2), top = py + 0.5f < h ? py + 0.5f : h, bottom = py - 0.5f > -h ? py - 0.5f : -h;
			if (top > bottom)
				sum += top - bottom;
		}
	}
	return sum / 32;
}

static float coverage(const gpu::Cover &c)
{
	if (c.m[0] < -1.5f)
		return disc_cover(c.d[0], c.d[1], c.d[2]);
	// The pixel's square, cut by each edge in turn
	float p[8][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}}, q[8][2];
	int n = 4;
	for (int e = 0; e < 4; e++) {
		if (c.m[e] < 0)
			continue;
		const float nx = cosf(c.m[e]), ny = sinf(c.m[e]);
		int k = 0;
		for (int j = 0; j < n; j++) {
			const float *a = p[j], *b = p[(j + 1) % n];
			const float da = c.d[e] + nx * a[0] + ny * a[1], db = c.d[e] + nx * b[0] + ny * b[1];
			if (da >= 0 && k < 8) {
				q[k][0] = a[0]; q[k][1] = a[1];
				k++;
			}
			if ((da >= 0) != (db >= 0) && k < 8) {
				const float t = da / (da - db);
				q[k][0] = a[0] + (b[0] - a[0]) * t; q[k][1] = a[1] + (b[1] - a[1]) * t;
				k++;
			}
		}
		if (k < 3)
			return 0;
		n = k;
		memcpy(p, q, sizeof(p));
	}
	float twice = 0;
	for (int j = 0; j < n; j++)
		twice += p[j][0] * p[(j + 1) % n][1] - p[(j + 1) % n][0] * p[j][1];
	return clamp01(0.5f * fabsf(twice));
}

// A unit's combiner (gpu_draw.h's Combine), as the shader's combine_unit()
// has it: 'out' from the unit's texel, its environment colour, the
// fragment's colour and what the unit before left
static void combine_unit(const gpu::Combine &cb, const float *texel, const float *other, const float *constant,
	const float *primary, const float *previous, float *out)
{
	float tx[4] = {texel[0], texel[1], texel[2], texel[3]}, ox[4] = {other[0], other[1], other[2], other[3]};
	if (cb.rgb & gpu::COMBINE_NO_COLOR)
		tx[0] = tx[1] = tx[2] = 0;
	if (cb.rgb & gpu::COMBINE_OTHER_NO_COLOR)
		ox[0] = ox[1] = ox[2] = 0;
	const float *source[4] = {tx, constant, primary, previous};
	float arg[3][4];
	for (int n = 0; n < 3; n++) {
		const unsigned rgb = (cb.rgb >> (3 + 4 * n)) & 15, alpha = (cb.alpha >> (3 + 3 * n)) & 7;
		// The texture is the other unit's where the argument's bit says so
		const float *from = (rgb & 3) == gpu::CS_TEXTURE && (cb.rgb & (gpu::COMBINE_OTHER_RGB << n)) ? ox : source[rgb & 3];
		for (int i = 0; i < 3; i++) {
			const float v = (rgb & 8) ? from[3] : from[i];
			arg[n][i] = (rgb & 4) ? 1 - v : v;
		}
		const float *from_alpha = (alpha & 3) == gpu::CS_TEXTURE && (cb.alpha & (gpu::COMBINE_OTHER_ALPHA << n)) ? ox : source[alpha & 3];
		arg[n][3] = (alpha & 4) ? 1 - from_alpha[3] : from_alpha[3];
	}
	const unsigned function[4] = {cb.rgb & 7u, cb.rgb & 7u, cb.rgb & 7u, cb.alpha & 7u};
	float dot = 0;
	for (int i = 0; i < 3; i++)
		dot += 4 * (arg[0][i] - 0.5f) * (arg[1][i] - 0.5f);
	for (int i = 0; i < 4; i++) {
		const float a0 = arg[0][i], a1 = arg[1][i], a2 = arg[2][i];
		float v = a0;
		switch (function[i]) {
		case gpu::CF_MODULATE: v = a0 * a1; break;
		case gpu::CF_ADD: v = a0 + a1; break;
		case gpu::CF_ADD_SIGNED: v = a0 + a1 - 0.5f; break;
		case gpu::CF_INTERPOLATE: v = a0 * a2 + a1 * (1 - a2); break;
		case gpu::CF_SUBTRACT: v = a0 - a1; break;
		case gpu::CF_DOT3_RGB: case gpu::CF_DOT3_RGBA: v = dot; break;
		}
		out[i] = clamp01(v * (i < 3 ? cb.rgb_scale : cb.alpha_scale));
	}
	if ((cb.rgb & 7) == gpu::CF_DOT3_RGBA)
		out[3] = out[0];
}

static void fragment(Target *t, const gpu::State &s, int x, int y, const gpu::Vertex &f, const gpu::VertexMore &m,
	const gpu::Cover *cover = NULL)
{
	if (s.scissor && (x < s.sx || y < s.sy || x >= s.sx + s.sw || y >= s.sy + s.sh))
		return;
	float c[4] = {f.r, f.g, f.b, f.a};
	float kd[3] = {f.kr, f.kg, f.kb}, ks[3] = {f.sr, f.sg, f.sb};
	if (s.image && s.image_mode) {
		// The picture over the pixels, as the shader's pixel_picture() has it
		const Texture *im = (const Texture *)s.image;
		const float u = (x + 0.5f - s.image_rect[0]) * s.image_rect[2], v = (y + 0.5f - s.image_rect[1]) * s.image_rect[3];
		int i = (int)floorf(u * im->w), j = (int)floorf(v * im->h);
		if (s.image_mode & gpu::IMAGE_REPEAT) {
			i = ((i % im->w) + im->w) % im->w;
			j = ((j % im->h) + im->h) % im->h;
		} else {
			i = i < 0 ? 0 : i >= im->w ? im->w - 1 : i;
			j = j < 0 ? 0 : j >= im->h ? im->h - 1 : j;
		}
		float p[4];
		unpack(im->levels[0][j * im->w + i], p);
		if (s.image_mode & gpu::IMAGE_MASK) {
			if (p[3] < 0.5f)
				return;
		} else {
			for (int k = 0; k < 3; k++) {
				c[k] = p[k];
				kd[k] = (s.image_mode & gpu::IMAGE_KD) ? p[k] : 1;
				ks[k] = (s.image_mode & gpu::IMAGE_KS) ? p[k] : 0;
			}
			c[3] = (s.image_mode & gpu::IMAGE_ALPHA_ONE) ? 1 : p[3];
			if (s.image_mode & gpu::IMAGE_FOG)
				for (int k = 0; k < 3; k++) {
					if (s.texture || (s.tex_op & gpu::TEXOP_COMBINE)) {
						kd[k] *= s.image_fog[3];
						ks[k] = ks[k] * s.image_fog[3] + s.image_fog[k];
					} else
						c[k] = c[k] * s.image_fog[3] + s.image_fog[k];
				}
		}
	}
	const bool combiners = (s.tex_op & gpu::TEXOP_COMBINE) != 0;
	float primary[4];
	for (int i = 0; i < 4; i++)
		primary[i] = c[i] = combiners ? clamp01(c[i]) : c[i];
	// Unit 1's texel, before unit 0 is done: unit 0's combiner may take it
	float t1[4] = {1, 1, 1, 1};
	if (s.env1 && s.texture1) {
		if (s.volume1 && s.hand1)
			hand_sample3((const Texture *)s.texture1, hand_of(s, 1), f.u1, f.v1, m.r1, s.filter1, t1);
		else if (s.volume1)
			sample3((const Texture *)s.texture1, f.u1, f.v1, m.r1, s.filter1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, t1);
		else if (s.hand1)
			hand_sample((const Texture *)s.texture1, hand_of(s, 1), f.u1, f.v1, s.filter1, t1);
		else
			sample((const Texture *)s.texture1, f.u1, f.v1, s.filter1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, t1,
				level_for((const Texture *)s.texture1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, s.max_level1, s.min_lod1, s.max_lod1));
	}
	float tx[4] = {1, 1, 1, 1};
	if (s.texture) {
		const bool given = s.sample & gpu::SAMPLE_GIVEN;
		if (s.volume && s.hand)
			hand_sample3((const Texture *)s.texture, hand_of(s, 0), f.u, f.v, m.r, s.filter, tx);
		else if (s.volume)
			sample3((const Texture *)s.texture, f.u, f.v, m.r, s.filter, given ? s.sample : 0, tx);
		else if (s.hand)
			hand_sample((const Texture *)s.texture, hand_of(s, 0), f.u, f.v, s.filter, tx);
		else
			sample((const Texture *)s.texture, f.u, f.v, s.filter, given ? s.sample : 0, tx,
				level_for((const Texture *)s.texture, given ? s.sample : 0, s.max_level, s.min_lod, s.max_lod));
		if (combiners) {
			float out[4];
			combine_unit(s.combine, tx, t1, s.env_color, primary, c, out);
			memcpy(c, out, sizeof(out));
		} else {
			float rgb[3] = {tx[0], tx[1], tx[2]}, alpha = c[3];
			if (s.tex_op & gpu::TEXOP_DECAL)
				for (int i = 0; i < 3; i++)
					rgb[i] = tx[3] * tx[i] + (1 - tx[3]) * c[i];
			else if (s.tex_op & gpu::TEXOP_ALPHA_BLEND)
				alpha += tx[3] * (s.env_color[3] - alpha);
			else if (s.tex_op & gpu::TEXOP_ALPHA_ADD)
				alpha += tx[3];
			else
				alpha *= tx[3];
			for (int i = 0; i < 3; i++) {
				if (s.tex_op & gpu::TEXOP_BLEND) rgb[i] = c[i] + tx[i] * (s.env_color[i] - c[i]);
				if (s.tex_op & gpu::TEXOP_MODULATE) rgb[i] *= kd[i];
				if (s.tex_op & gpu::TEXOP_HIGHLIGHT) rgb[i] += ks[i];
				c[i] = rgb[i];
			}
			c[3] = alpha;
		}
	}
	if (s.env1 && s.texture1) {
		const float *e = s.env_color1;
		for (int i = 0; i < 4; i++)
			c[i] = clamp01(c[i]);		// Each unit's result is clamped before the next takes it
		if (combiners) {
			float out[4];
			combine_unit(s.combine1, t1, tx, e, primary, c, out);
			memcpy(c, out, sizeof(out));
		} else if (s.env1 == gpu::ENV1_MODULATE) {
			for (int i = 0; i < 4; i++) c[i] *= t1[i];
		} else if (s.env1 == gpu::ENV1_REPLACE) {
			for (int i = 0; i < 4; i++) c[i] = t1[i];
		} else if (s.env1 == gpu::ENV1_ADD) {
			for (int i = 0; i < 3; i++) c[i] += t1[i];
			c[3] *= t1[3];
		} else if (s.env1 == gpu::ENV1_DECAL) {
			for (int i = 0; i < 3; i++) c[i] = c[i] * (1 - t1[3]) + t1[i] * t1[3];
		} else if (s.env1 == gpu::ENV1_BLEND) {
			for (int i = 0; i < 3; i++) c[i] += t1[i] * (e[i] - c[i]);
			c[3] *= t1[3];
		} else if (s.env1 == gpu::ENV1_REPLACE_RGB) {
			for (int i = 0; i < 3; i++) c[i] = t1[i];
		} else if (s.env1 == gpu::ENV1_REPLACE_ALPHA)
			c[3] = t1[3];
		else if (s.env1 == gpu::ENV1_ADD_ALL) {
			for (int i = 0; i < 4; i++) c[i] += t1[i];
		} else
			for (int i = 0; i < 4; i++) c[i] += t1[i] * (e[i] - c[i]);
	}
	// With combiners the fog comes once both units are done: the colour
	// times kd, plus ks
	if (combiners)
		for (int i = 0; i < 3; i++) {
			if (s.tex_op & gpu::TEXOP_MODULATE) c[i] *= kd[i];
			if (s.tex_op & gpu::TEXOP_HIGHLIGHT) c[i] += ks[i];
		}
	// The colour sum, once the textures are done
	c[0] = std::min(c[0] + m.sum_r, 1 - m.less_r);
	c[1] = std::min(c[1] + m.sum_g, 1 - m.less_g);
	c[2] = std::min(c[2] + m.sum_b, 1 - m.less_b);
	if (cover) {
		const float part = coverage(*cover);
		if (part <= 0)
			return;
		c[3] = clamp01(c[3]) * part;
	}
	if (s.alpha_func && !compare(s.alpha_func, c[3], s.alpha_ref))
		return;
	for (int i = 0; i < 4; i++)
		c[i] = clamp01(c[i]);

	const int at = y * t->w + x;
	const bool zpass = !s.z_func || compare(s.z_func, f.z, t->zs->depth[at]);
	if (s.stencil_test && t->stencil) {
		const uint8 old = t->zs->sten[at];
		const bool spass = compare(s.stencil_func, s.stencil_ref & s.stencil_mask, old & s.stencil_mask);
		const uint8 op = !spass ? s.stencil_fail : zpass ? s.stencil_zpass : s.stencil_zfail;
		t->zs->sten[at] = (old & ~s.stencil_write) | (stencil_result(op, old, s.stencil_ref) & s.stencil_write);
		if (!spass)
			return;
	}
	if (!zpass)
		return;
	if (s.z_write && s.z_func)
		t->zs->depth[at] = f.z;

	const uint32 old = t->color[at];
	float dst[4] = {((old >> 16) & 255) / 255.0f, ((old >> 8) & 255) / 255.0f, (old & 255) / 255.0f, (old >> 24) / 255.0f};
	// The colour as drawn, one minus it, or one (State::src_mode)
	if (s.src_mode == gpu::SRC_INVERTED || s.src_mode == gpu::SRC_ONE)
		for (int i = 0; i < 4; i++)
			c[i] = s.src_mode == gpu::SRC_ONE ? 1 : 1 - c[i];
	if (!s.logic_op && s.src_factor != gpu::BF_RAVE
			&& !(s.src_factor == gpu::BF_ONE && s.dst_factor == gpu::BF_ZERO && s.blend_op <= gpu::BO_SUBTRACT)) {
		float fs[4], fd[4];
		factor(s.src_factor, c, dst, s.blend_constant, fs);
		factor(s.dst_factor, c, dst, s.blend_constant, fd);
		for (int i = 0; i < 4; i++) {
			const float a = c[i] * fs[i], b = dst[i] * fd[i];
			switch (s.blend_op) {
			case gpu::BO_SUBTRACT: c[i] = clamp01(a - b); break;
			case gpu::BO_REVERSE_SUBTRACT: c[i] = clamp01(b - a); break;
			case gpu::BO_MIN: c[i] = c[i] < dst[i] ? c[i] : dst[i]; break;
			case gpu::BO_MAX: c[i] = c[i] > dst[i] ? c[i] : dst[i]; break;
			default: c[i] = clamp01(a + b); break;
			}
		}
	}
	uint32 logic = 0;
	if (s.logic_op) {
		// Bit by bit, on the numbers the target keeps (b g r a from the low byte)
		const uint32 sb = (uint32)(c[3] * 255 + 0.5f) << 24 | (uint32)(c[0] * 255 + 0.5f) << 16
			| (uint32)(c[1] * 255 + 0.5f) << 8 | (uint32)(c[2] * 255 + 0.5f);
		switch (s.logic_op) {
		case gpu::LOGIC_CLEAR: logic = 0; break;
		case gpu::LOGIC_AND: logic = sb & old; break;
		case gpu::LOGIC_AND_REVERSE: logic = sb & ~old; break;
		case gpu::LOGIC_COPY: logic = sb; break;
		case gpu::LOGIC_AND_INVERTED: logic = ~sb & old; break;
		case gpu::LOGIC_NOOP: logic = old; break;
		case gpu::LOGIC_XOR: logic = sb ^ old; break;
		case gpu::LOGIC_OR: logic = sb | old; break;
		case gpu::LOGIC_NOR: logic = ~(sb | old); break;
		case gpu::LOGIC_EQUIV: logic = ~(sb ^ old); break;
		case gpu::LOGIC_INVERT: logic = ~old; break;
		case gpu::LOGIC_OR_REVERSE: logic = sb | ~old; break;
		case gpu::LOGIC_COPY_INVERTED: logic = ~sb; break;
		case gpu::LOGIC_OR_INVERTED: logic = ~sb | old; break;
		case gpu::LOGIC_NAND: logic = ~(sb & old); break;
		default: logic = 0xffffffffu; break;
		}
		c[0] = ((logic >> 16) & 255) / 255.0f;
		c[1] = ((logic >> 8) & 255) / 255.0f;
		c[2] = (logic & 255) / 255.0f;
		c[3] = (logic >> 24) / 255.0f;
	}
	for (int i = 0; i < 4; i++)
		if (s.color_mask_off & (1 << i))
			c[i] = dst[i];
	t->color[at] = (uint32)(c[3] * 255 + 0.5f) << 24 | (uint32)(c[0] * 255 + 0.5f) << 16
		| (uint32)(c[1] * 255 + 0.5f) << 8 | (uint32)(c[2] * 255 + 0.5f);
}

// more: the three vertices' VertexMore, or NULL for zeros. cov: their
// Covers, for a triangle drawn by coverage, whose VertexMore is in them.
static void triangle(Target *t, const gpu::State &s, const gpu::Vertex *v, const gpu::VertexMore *more, const gpu::Cover *cov = NULL)
{
	static const gpu::VertexMore none[3];
	const gpu::VertexMore *q[3] = {more ? &more[0] : &none[0], more ? &more[1] : &none[1], more ? &more[2] : &none[2]};
	if (cov)
		for (int i = 0; i < 3; i++)
			q[i] = &cov[i].more;
	double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
	if (area == 0)
		return;
	const gpu::Vertex *p[3] = {&v[0], &v[1], &v[2]};
	const gpu::Cover *pc[3] = {cov, cov ? cov + 1 : NULL, cov ? cov + 2 : NULL};
	if (area < 0) {
		p[1] = &v[2];
		p[2] = &v[1];
		const gpu::VertexMore *swap = q[1];
		q[1] = q[2];
		q[2] = swap;
		pc[1] = cov ? cov + 2 : NULL;
		pc[2] = cov ? cov + 1 : NULL;
		area = -area;
	}
	float minx = p[0]->x, maxx = minx, miny = p[0]->y, maxy = miny;
	for (int i = 1; i < 3; i++) {
		if (p[i]->x < minx) minx = p[i]->x;
		if (p[i]->x > maxx) maxx = p[i]->x;
		if (p[i]->y < miny) miny = p[i]->y;
		if (p[i]->y > maxy) maxy = p[i]->y;
	}
	int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > t->w) x1 = t->w;
	if (y1 > t->h) y1 = t->h;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			const double px = x + 0.5, py = y + 0.5;
			double w[3];
			bool in = true;
			for (int i = 0; i < 3 && in; i++) {
				const gpu::Vertex *a = p[(i + 1) % 3], *b = p[(i + 2) % 3];
				const double ex = (double)b->x - a->x, ey = (double)b->y - a->y;
				w[i] = ex * (py - a->y) - ey * (px - a->x);
				// An edge the centre is on counts when it is a top or a left edge
				if (w[i] < 0 || (w[i] == 0 && !(ey < 0 || (ey == 0 && ex > 0))))
					in = false;
			}
			if (!in)
				continue;
			gpu::Vertex f;
			double iw = 0;
			for (int i = 0; i < 3; i++) {
				w[i] /= area;
				iw += w[i] * p[i]->inv_w;
			}
#define LIN(m) f.m = (float)(w[0] * p[0]->m + w[1] * p[1]->m + w[2] * p[2]->m)
#define PERSP(m) f.m = (float)((w[0] * p[0]->m * p[0]->inv_w + w[1] * p[1]->m * p[1]->inv_w + w[2] * p[2]->m * p[2]->inv_w) / iw)
			LIN(z);
			PERSP(r); PERSP(g); PERSP(b); PERSP(a); PERSP(kr); PERSP(kg); PERSP(kb); PERSP(sr); PERSP(sg); PERSP(sb);
			// u and v come divided by w; unit 1's by nothing, with g1 the divisor
			f.u = (float)((w[0] * p[0]->u + w[1] * p[1]->u + w[2] * p[2]->u) / iw);
			f.v = (float)((w[0] * p[0]->v + w[1] * p[1]->v + w[2] * p[2]->v) / iw);
			LIN(u1); LIN(v1); LIN(g1);
			if (f.g1 != 0) {
				f.u1 /= f.g1;
				f.v1 /= f.g1;
			}
#undef LIN
#undef PERSP
			// VertexMore: r as u, r1 as u1, the secondary colour as the colour
			gpu::VertexMore m;
			m.r = (float)((w[0] * q[0]->r + w[1] * q[1]->r + w[2] * q[2]->r) / iw);
			m.r1 = (float)(w[0] * q[0]->r1 + w[1] * q[1]->r1 + w[2] * q[2]->r1);
			if (f.g1 != 0)
				m.r1 /= f.g1;
#define PERSP(k) m.k = (float)((w[0] * q[0]->k * p[0]->inv_w + w[1] * q[1]->k * p[1]->inv_w + w[2] * q[2]->k * p[2]->inv_w) / iw)
			PERSP(sum_r); PERSP(sum_g); PERSP(sum_b);
			PERSP(less_r); PERSP(less_g); PERSP(less_b);
#undef PERSP
			if (cov) {
				gpu::Cover fc = *pc[0];			// m is the same at all three
				for (int i = 0; i < 4; i++)
					fc.d[i] = (float)(w[0] * pc[0]->d[i] + w[1] * pc[1]->d[i] + w[2] * pc[2]->d[i]);
				fragment(t, s, x, y, f, m, &fc);
			} else
				fragment(t, s, x, y, f, m);
		}
}

}	// namespace soft_gpu

namespace gpu {

bool Available() { return true; }
const char *DriverName() { return "software, for tests"; }
int TextureUnits() { return soft_gpu::units; }

void *TargetNew(int w, int h, bool stencil)
{
	soft_gpu::Target *t = new soft_gpu::Target{w, h, stencil, std::vector<uint32>(w * h), std::vector<float>(w * h, 1.0f),
		std::vector<uint8>(w * h), NULL};
	t->zs = t;
	return t;
}
void *TargetNewColor(void *target)
{
	soft_gpu::Target *of = (soft_gpu::Target *)target;
	return new soft_gpu::Target{of->w, of->h, of->stencil, std::vector<uint32>(of->w * of->h), std::vector<float>(),
		std::vector<uint8>(), of};
}
bool TargetHasStencil(void *target) { return ((soft_gpu::Target *)target)->stencil; }
void TargetDelete(void *target) { delete (soft_gpu::Target *)target; }

void *TextureNewLevels(int w, int h, int levels)
{
	soft_gpu::Texture *t = new soft_gpu::Texture{w, h, std::vector<std::vector<uint32> >(levels), 0};
	for (int i = 0; i < levels; i++)
		t->levels[i].resize((size_t)((w >> i) ? (w >> i) : 1) * ((h >> i) ? (h >> i) : 1));
	return t;
}
void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb)
{
	soft_gpu::Texture *t = (soft_gpu::Texture *)texture;
	const int lw = (t->w >> level) ? (t->w >> level) : 1;
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; i++)
			t->levels[level][(y + j) * lw + x + i] = argb[j * w + i];
}
void *TextureNew(int w, int h, const uint32 *argb)
{
	void *t = TextureNewLevels(w, h, 1);
	TextureUpdateRect(t, 0, 0, 0, w, h, argb);
	return t;
}
void TextureUpdate(void *texture, int w, int h, const uint32 *argb) { TextureUpdateRect(texture, 0, 0, 0, w, h, argb); }
void TextureUpdateFresh(void *texture, int x, int y, int w, int h, const uint32 *argb) { TextureUpdateRect(texture, 0, x, y, w, h, argb); }
void TextureDelete(void *texture) { delete (soft_gpu::Texture *)texture; }

bool Volumes() { return true; }
bool Combiners() { return true; }
void PrepareCombiners() {}
void *TextureNew3D(int w, int h, int d, int levels)
{
	soft_gpu::Texture *t = new soft_gpu::Texture{w, h, std::vector<std::vector<uint32> >(levels), 0};
	t->d = d;
	for (int i = 0; i < levels; i++)
		t->levels[i].resize((size_t)((w >> i) ? (w >> i) : 1) * ((h >> i) ? (h >> i) : 1) * ((d >> i) ? (d >> i) : 1));
	return t;
}
void TextureUpdateBox(void *texture, int level, int x, int y, int z, int w, int h, int d, const uint32 *argb)
{
	soft_gpu::Texture *t = (soft_gpu::Texture *)texture;
	const int lw = (t->w >> level) ? (t->w >> level) : 1, lh = (t->h >> level) ? (t->h >> level) : 1;
	for (int k = 0; k < d; k++)
		for (int j = 0; j < h; j++)
			for (int i = 0; i < w; i++)
				t->levels[level][((size_t)(z + k) * lh + y + j) * lw + x + i] = argb[((size_t)k * h + j) * w + i];
}

void Draw(void *target, const State &s, const Vertex *v, int n, const VertexMore *more)
{
	for (int i = 0; i + 2 < n; i += 3)
		soft_gpu::triangle((soft_gpu::Target *)target, s, v + i, more ? more + i : NULL);
}

void DrawCovered(void *target, const State &s, const Vertex *v, const Cover *c, int n)
{
	for (int i = 0; i + 2 < n; i += 3)
		soft_gpu::triangle((soft_gpu::Target *)target, s, v + i, NULL, c + i);
}

void Clear(void *target, bool color, bool depth, const float *argb, bool stencil, uint8 stencil_value)
{
	soft_gpu::Target *t = (soft_gpu::Target *)target;
	if (color) {
		uint32 p = 0;
		for (int i = 0; i < 4; i++)
			p |= (uint32)(soft_gpu::clamp01(argb[i]) * 255 + 0.5f) << (24 - 8 * i);
		t->color.assign(t->color.size(), p);
	}
	if (depth)
		t->zs->depth.assign(t->zs->depth.size(), 1.0f);
	if (stencil)
		t->zs->sten.assign(t->zs->sten.size(), stencil_value);
}
void Discard(void *) {}
void Flush(void *) {}
void Wait(void *) {}

bool Finish(void *target, uint32 *pixels)
{
	soft_gpu::Target *t = (soft_gpu::Target *)target;
	memcpy(pixels, &t->color[0], t->color.size() * 4);
	return true;
}
bool FinishRect(void *target, uint32 *pixels, int x, int y, int w, int h)
{
	soft_gpu::Target *t = (soft_gpu::Target *)target;
	for (int j = y; j < y + h; j++)
		memcpy(pixels + (size_t)j * t->w + x, &t->color[(size_t)j * t->w + x], (size_t)w * 4);
	return true;
}
bool FinishLater(void *) { return true; }
const uint32 *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

}

#endif
