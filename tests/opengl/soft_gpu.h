// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// A small software GPU for the tests: gpu.h's calls, drawn on the CPU as
// tools/gpu/shaders/rave.frag.hlsl draws them, so that the state machine's
// pictures can be read back without a GPU. Triangles cover the pixels
// whose centres are inside them (top and left edges count); textures are
// sampled at level 0. Include it once, in the test's own file.
#ifndef SOFT_GPU_H
#define SOFT_GPU_H

#include "../../SheepRazor/src/gpu/gpu.h"

#include <math.h>
#include <vector>

namespace soft_gpu {

struct Texture {
	int w, h;
	std::vector<std::vector<uint32> > levels;
};

struct Target {
	int w, h;
	bool stencil;
	std::vector<uint32> color;		// 0xAARRGGBB, top row first
	std::vector<float> depth;
	std::vector<uint8> sten;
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

static void texel(const Texture *t, int x, int y, bool clamp_s, bool clamp_t, float *out)
{
	const int w = t->w, h = t->h;
	x = clamp_s ? (x < 0 ? 0 : x >= w ? w - 1 : x) : ((x % w) + w) % w;
	y = clamp_t ? (y < 0 ? 0 : y >= h ? h - 1 : y) : ((y % h) + h) % h;
	const uint32 p = t->levels[0][y * w + x];
	out[0] = ((p >> 16) & 255) / 255.0f;
	out[1] = ((p >> 8) & 255) / 255.0f;
	out[2] = (p & 255) / 255.0f;
	out[3] = (p >> 24) / 255.0f;
}

static void sample(const Texture *t, float u, float v, bool linear, uint8 bits, float *out)
{
	const bool cs = bits & gpu::SAMPLE_CLAMP_S, ct = bits & gpu::SAMPLE_CLAMP_T;
	if (!linear) {
		texel(t, (int)floorf(u * t->w), (int)floorf(v * t->h), cs, ct, out);
		return;
	}
	const float fx = u * t->w - 0.5f, fy = v * t->h - 0.5f;
	const int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	const float ax = fx - x0, ay = fy - y0;
	float a[4], b[4], c[4], d[4];
	texel(t, x0, y0, cs, ct, a);
	texel(t, x0 + 1, y0, cs, ct, b);
	texel(t, x0, y0 + 1, cs, ct, c);
	texel(t, x0 + 1, y0 + 1, cs, ct, d);
	for (int i = 0; i < 4; i++)
		out[i] = (a[i] * (1 - ax) + b[i] * ax) * (1 - ay) + (c[i] * (1 - ax) + d[i] * ax) * ay;
}

// A unit's texture sampled by hand (gpu_draw.h's HAND_ bits), as the
// shader's hand_texel() and hand_level() do it, at level 0
struct Hand {
	uint8 bits;
	int w, h;
	const float *border;
	bool clamp_s, clamp_t;
};

static void unpack(uint32 p, float *out)
{
	out[0] = ((p >> 16) & 255) / 255.0f;
	out[1] = ((p >> 8) & 255) / 255.0f;
	out[2] = (p & 255) / 255.0f;
	out[3] = (p >> 24) / 255.0f;
}

static void hand_texel(const Texture *t, const Hand &h, int x, int y, float *out)
{
	const int w = h.w, ht = h.h;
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
		// The texture is the image of all the levels with their borders; level 0 is first
		const int ax = 1 + (x < -1 ? -1 : x > w ? w : x), ay = (h.bits & gpu::HAND_1D) ? 0 : 1 + (y < -1 ? -1 : y > ht ? ht : y);
		unpack(t->levels[0][ay * t->w + ax], out);
	} else if (x < 0 || x >= w || y < 0 || y >= ht)
		memcpy(out, h.border, 4 * sizeof(float));
	else
		unpack(t->levels[0][y * t->w + x], out);
}

static void hand_sample(const Texture *t, const Hand &h, float u, float v, bool linear, float *out)
{
	if (h.clamp_s)
		u = clamp01(u);
	if (h.clamp_t)
		v = clamp01(v);
	const float x = u * h.w, y = v * h.h;
	if (!linear) {
		int i = (int)floorf(x), j = (int)floorf(y);
		if (h.clamp_s && i > h.w - 1) i = h.w - 1;
		if (h.clamp_t && j > h.h - 1) j = h.h - 1;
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

static void factor(uint8 f, const float *src, const float *dst, float *out)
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

static void fragment(Target *t, const gpu::State &s, int x, int y, const gpu::Vertex &f, const gpu::Cover *cover = NULL)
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
					if (s.texture) {
						kd[k] *= s.image_fog[3];
						ks[k] = ks[k] * s.image_fog[3] + s.image_fog[k];
					} else
						c[k] = c[k] * s.image_fog[3] + s.image_fog[k];
				}
		}
	}
	if (s.texture) {
		float tx[4];
		const bool given = s.sample & gpu::SAMPLE_GIVEN;
		if (s.hand) {
			const Hand h = {s.hand, s.tex_w, s.tex_h, s.border_color, (s.sample & gpu::SAMPLE_CLAMP_S) != 0, (s.sample & gpu::SAMPLE_CLAMP_T) != 0};
			hand_sample((const Texture *)s.texture, h, f.u, f.v, s.filter, tx);
		} else
			sample((const Texture *)s.texture, f.u, f.v, s.filter, given ? s.sample : 0, tx);
		float rgb[3] = {tx[0], tx[1], tx[2]}, alpha = c[3];
		if (s.tex_op & gpu::TEXOP_DECAL)
			for (int i = 0; i < 3; i++)
				rgb[i] = tx[3] * tx[i] + (1 - tx[3]) * c[i];
		else
			alpha *= tx[3];
		for (int i = 0; i < 3; i++) {
			if (s.tex_op & gpu::TEXOP_MODULATE) rgb[i] *= kd[i];
			if (s.tex_op & gpu::TEXOP_HIGHLIGHT) rgb[i] += ks[i];
			c[i] = rgb[i];
		}
		c[3] = alpha;
	}
	if (s.env1 && s.texture1) {
		float t1[4];
		if (s.hand1) {
			const Hand h = {s.hand1, s.tex_w1, s.tex_h1, s.border_color1, (s.sample1 & gpu::SAMPLE_CLAMP_S) != 0,
				(s.sample1 & gpu::SAMPLE_CLAMP_T) != 0};
			hand_sample((const Texture *)s.texture1, h, f.u1, f.v1, s.filter1, t1);
		} else
			sample((const Texture *)s.texture1, f.u1, f.v1, s.filter1, s.sample1 & gpu::SAMPLE_GIVEN ? s.sample1 : 0, t1);
		if (s.env1 == 1) for (int i = 0; i < 4; i++) c[i] *= t1[i];
		else if (s.env1 == 2) for (int i = 0; i < 4; i++) c[i] = t1[i];
		else if (s.env1 == 3) { for (int i = 0; i < 3; i++) c[i] += t1[i]; c[3] *= t1[3]; }
		else for (int i = 0; i < 3; i++) c[i] = c[i] * (1 - t1[3]) + t1[i] * t1[3];
	}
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
	const bool zpass = !s.z_func || compare(s.z_func, f.z, t->depth[at]);
	if (s.stencil_test && t->stencil) {
		const uint8 old = t->sten[at];
		const bool spass = compare(s.stencil_func, s.stencil_ref & s.stencil_mask, old & s.stencil_mask);
		const uint8 op = !spass ? s.stencil_fail : zpass ? s.stencil_zpass : s.stencil_zfail;
		t->sten[at] = (old & ~s.stencil_write) | (stencil_result(op, old, s.stencil_ref) & s.stencil_write);
		if (!spass)
			return;
	}
	if (!zpass)
		return;
	if (s.z_write && s.z_func)
		t->depth[at] = f.z;

	const uint32 old = t->color[at];
	float dst[4] = {((old >> 16) & 255) / 255.0f, ((old >> 8) & 255) / 255.0f, (old & 255) / 255.0f, (old >> 24) / 255.0f};
	if (!s.logic_op && s.src_factor != gpu::BF_RAVE && !(s.src_factor == gpu::BF_ONE && s.dst_factor == gpu::BF_ZERO)) {
		float fs[4], fd[4];
		factor(s.src_factor, c, dst, fs);
		factor(s.dst_factor, c, dst, fd);
		for (int i = 0; i < 4; i++)
			c[i] = clamp01(c[i] * fs[i] + dst[i] * fd[i]);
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

// cov: the three vertices' Covers, for a triangle drawn by coverage
static void triangle(Target *t, const gpu::State &s, const gpu::Vertex *v, const gpu::Cover *cov = NULL)
{
	double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
	if (area == 0)
		return;
	const gpu::Vertex *p[3] = {&v[0], &v[1], &v[2]};
	const gpu::Cover *pc[3] = {cov, cov ? cov + 1 : NULL, cov ? cov + 2 : NULL};
	if (area < 0) {
		p[1] = &v[2];
		p[2] = &v[1];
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
			if (cov) {
				gpu::Cover fc = *pc[0];			// m is the same at all three
				for (int i = 0; i < 4; i++)
					fc.d[i] = (float)(w[0] * pc[0]->d[i] + w[1] * pc[1]->d[i] + w[2] * pc[2]->d[i]);
				fragment(t, s, x, y, f, &fc);
			} else
				fragment(t, s, x, y, f);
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
		std::vector<uint8>(w * h)};
	return t;
}
bool TargetHasStencil(void *target) { return ((soft_gpu::Target *)target)->stencil; }
void TargetDelete(void *target) { delete (soft_gpu::Target *)target; }

void *TextureNewLevels(int w, int h, int levels)
{
	soft_gpu::Texture *t = new soft_gpu::Texture{w, h, std::vector<std::vector<uint32> >(levels)};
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

void Draw(void *target, const State &s, const Vertex *v, int n)
{
	for (int i = 0; i + 2 < n; i += 3)
		soft_gpu::triangle((soft_gpu::Target *)target, s, v + i);
}

void DrawCovered(void *target, const State &s, const Vertex *v, const Cover *c, int n)
{
	for (int i = 0; i + 2 < n; i += 3)
		soft_gpu::triangle((soft_gpu::Target *)target, s, v + i, c + i);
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
		t->depth.assign(t->depth.size(), 1.0f);
	if (stencil)
		t->sten.assign(t->sten.size(), stencil_value);
}
void Discard(void *) {}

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
