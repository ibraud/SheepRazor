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

static void fragment(Target *t, const gpu::State &s, int x, int y, const gpu::Vertex &f, const gpu::VertexMore &m)
{
	if (s.scissor && (x < s.sx || y < s.sy || x >= s.sx + s.sw || y >= s.sy + s.sh))
		return;
	float c[4] = {f.r, f.g, f.b, f.a};
	if (s.texture) {
		float tx[4];
		const bool given = s.sample & gpu::SAMPLE_GIVEN;
		if (s.volume)
			sample3((const Texture *)s.texture, f.u, f.v, m.r, s.filter, given ? s.sample : 0, tx);
		else
			sample((const Texture *)s.texture, f.u, f.v, s.filter, given ? s.sample : 0, tx,
				level_for((const Texture *)s.texture, given ? s.sample : 0, s.max_level, s.min_lod, s.max_lod));
		float rgb[3] = {tx[0], tx[1], tx[2]}, alpha = c[3];
		if (s.tex_op & gpu::TEXOP_DECAL)
			for (int i = 0; i < 3; i++)
				rgb[i] = tx[3] * tx[i] + (1 - tx[3]) * c[i];
		else
			alpha *= tx[3];
		const float kd[3] = {f.kr, f.kg, f.kb}, ks[3] = {f.sr, f.sg, f.sb};
		for (int i = 0; i < 3; i++) {
			if (s.tex_op & gpu::TEXOP_MODULATE) rgb[i] *= kd[i];
			if (s.tex_op & gpu::TEXOP_HIGHLIGHT) rgb[i] += ks[i];
			c[i] = rgb[i];
		}
		c[3] = alpha;
	}
	if (s.env1 && s.texture1) {
		float t1[4];
		if (s.volume1)
			sample3((const Texture *)s.texture1, f.u1, f.v1, m.r1, s.filter1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, t1);
		else
			sample((const Texture *)s.texture1, f.u1, f.v1, s.filter1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, t1,
				level_for((const Texture *)s.texture1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, s.max_level1, s.min_lod1, s.max_lod1));
		if (s.env1 == 1) for (int i = 0; i < 4; i++) c[i] *= t1[i];
		else if (s.env1 == 2) for (int i = 0; i < 4; i++) c[i] = t1[i];
		else if (s.env1 == 3) { for (int i = 0; i < 3; i++) c[i] += t1[i]; c[3] *= t1[3]; }
		else for (int i = 0; i < 3; i++) c[i] = c[i] * (1 - t1[3]) + t1[i] * t1[3];
	}
	// The colour sum, once the textures are done
	c[0] = std::min(c[0] + m.sum_r, 1 - m.less_r);
	c[1] = std::min(c[1] + m.sum_g, 1 - m.less_g);
	c[2] = std::min(c[2] + m.sum_b, 1 - m.less_b);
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
	if (s.src_factor != gpu::BF_RAVE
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
	for (int i = 0; i < 4; i++)
		if (s.color_mask_off & (1 << i))
			c[i] = dst[i];
	t->color[at] = (uint32)(c[3] * 255 + 0.5f) << 24 | (uint32)(c[0] * 255 + 0.5f) << 16
		| (uint32)(c[1] * 255 + 0.5f) << 8 | (uint32)(c[2] * 255 + 0.5f);
}

static void triangle(Target *t, const gpu::State &s, const gpu::Vertex *v, const gpu::VertexMore *more)
{
	static const gpu::VertexMore none[3];
	const gpu::VertexMore *q[3] = {more ? &more[0] : &none[0], more ? &more[1] : &none[1], more ? &more[2] : &none[2]};
	double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
	if (area == 0)
		return;
	const gpu::Vertex *p[3] = {&v[0], &v[1], &v[2]};
	if (area < 0) {
		p[1] = &v[2];
		p[2] = &v[1];
		const gpu::VertexMore *swap = q[1];
		q[1] = q[2];
		q[2] = swap;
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
void TextureDelete(void *texture) { delete (soft_gpu::Texture *)texture; }

bool Volumes() { return true; }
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

bool Finish(void *target, uint32 *pixels)
{
	soft_gpu::Target *t = (soft_gpu::Target *)target;
	memcpy(pixels, &t->color[0], t->color.size() * 4);
	return true;
}
bool FinishLater(void *) { return true; }
const uint32 *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

}

#endif
