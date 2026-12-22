/*
 *  gl_context.cpp - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  OpenGL 1.1 on the CPU as far as the vertices go: transformation,
 *  texture coordinate generation (glTexGen), fog, clipping against the near and
 *  far planes, w and the user clip planes, culling, and polygon offset happen
 *  here. What is left is triangles in pixels, and those go to the RAVE
 *  engine's GPU drawing (rave_gpu.h) as they are. Raster images (glDrawPixels,
 *  glBitmap) are textures drawn as rectangles there.
 *
  *  Two texture units, as ARB_multitexture names them (GL_TEXTURE0_ARB and
 *  GL_TEXTURE1_ARB; the engine's count is rave_gpu::TextureUnits()). Each
 *  has its own enable, binding, environment, texture matrix, current
 *  coordinates, texture generation and client array. Unit 1 is drawn after
 *  unit 0, as the environments say; see make_state().
 *
 *  Lighting (gl_light.h) is worked out per vertex here, from the eye-space
 *  position and normal, and its colours feed the same path as glColor.
 *
 *  Display lists keep the calls made between glNewList and glEndList. A
 *  call that reads guest memory has its data copied when it is recorded,
 *  and a list runs with those copies in place of the guest's memory.
 *
 *  The stencil buffer is on the GPU with the depth buffer, per context:
 *  see rave_gpu::TargetNew. Raster images (glDrawPixels, glBitmap) are
 *  textures drawn as rectangles there.
 *
 *  Not done yet: colour-index and luminance images and pixel
 *  transfer maps for glDrawPixels (and the other formats and packed types it
 *  does not read), and more. Each is noted once in the log when the guest
 *  asks for it.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../rave/rave_gpu.h"
#include "gl_context.h"
#include "gl_enums.h"
#include "gl_guest.h"
#include "gl_light.h"
#include "gl_log.h"
#include "gl_math.h"
#include "gl_pixels.h"
#include "gl_primitive.h"
#include "gl_state.h"
#include "gl_texgen.h"

#include <math.h>
#include <string.h>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace gl {

namespace {

// Names of the calls, for the variants of glVertex, glColor and so on
const char *const names[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "gl_functions.inc"
#undef GL_FUNCTION
};

// How many arguments each call takes
const int nargs[] = {
#define GL_FUNCTION(n, name, ret, args) (int)(sizeof(args) - 1),
#include "gl_functions.inc"
#undef GL_FUNCTION
};

// What the variants of glVertex, glColor and the rest are
enum { IM_NONE, IM_VERTEX, IM_COLOR, IM_TEXCOORD, IM_NORMAL, IM_MULTITEXCOORD, IM_RASTERPOS, IM_INDEX };
struct Immediate {
	uint8 what = IM_NONE;
	uint8 count = 0;
	uint32 type = 0;
	bool vector = false;
};
Immediate immediate[F_COUNT];

// What does a call: its number comes with it, for those that do several
typedef uint32 (*Handler)(Context *c, int f, const Arg *a);
struct CallEntry {
	int f;				// -1 ends a table
	Handler handler;
};
Handler handlers[F_COUNT];		// NULL for a call we do not have
bool unlisted[F_COUNT];			// A display list does not keep it


bool read_matrix(uint32 addr, bool dbl, Matrix &m)
{
	if (!readable(addr, dbl ? 128 : 64))
		return false;
	const uint8 *p = host_addr(addr);
	for (int i = 0; i < 16; i++)
		m.m[i] = dbl ? (float)bed(p + 8 * i) : bef(p + 4 * i);
	for (int i = 0; i < 16; i += 4)
		Note("column %d: %g %g %g %g", i / 4, m.m[i], m.m[i + 1], m.m[i + 2], m.m[i + 3]);
	return true;
}


// --- Textures ---

Texture *find_texture(Context *c, uint32 name)
{
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	return i == c->shared->textures.end() ? NULL : &i->second;
}

Texture &bound_texture(Context *c)
{
	return c->shared->textures[c->a.tu[c->active_unit].bound_2d];
}

// The base format of an internal format, or 0 for one that is not
uint32 base_format(uint32 internal)
{
	switch (internal) {
	case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
		return GL_LUMINANCE;
	case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2:
	case GL_LUMINANCE8_ALPHA8: case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16:
		return GL_LUMINANCE_ALPHA;
	case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10:
	case GL_RGB12: case GL_RGB16:
		return GL_RGB;
	case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case GL_RGB10_A2:
	case GL_RGBA12: case GL_RGBA16:
		return GL_RGBA;
	case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
		return GL_ALPHA;
	case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
		return GL_INTENSITY;
	}
	return 0;
}

bool has_alpha(uint32 base)
{
	return base == GL_RGBA || base == GL_LUMINANCE_ALPHA || base == GL_ALPHA || base == GL_INTENSITY;
}

int format_components(uint32 format)
{
	switch (format) {
	case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
	case GL_LUMINANCE_ALPHA: return 2;
	case GL_RGB: case GL_BGR_EXT: return 3;
	case GL_RGBA: case GL_BGRA_EXT: return 4;
	}
	return 0;
}

// The guest's image as 0xAARRGGBB in the texture's base format. False if
// we cannot read it.
bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	const int n = format_components(format);
	const int size = type_size(type);
	if (n == 0 || size == 0 || type == GL_DOUBLE) {
		Missing("a texture image format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return false;
	}
	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const int group = n * size;
	const int align = c->ca.unpack_alignment;
	uint32 row_bytes = row_length * group;
	if (size < align)
		row_bytes = (row_bytes + align - 1) / align * align;
	const uint32 start = addr + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * group;
	if (!readable(start, (h - 1) * row_bytes + w * group))
		return false;
	if (c->ca.unpack_swap && size > 1)
		Missing("GL_UNPACK_SWAP_BYTES");

	out.resize(w * h);
	const uint8 *src = host_addr(start);
	for (int y = 0; y < h; y++) {
		const uint8 *p = src + y * row_bytes;
		for (int x = 0; x < w; x++, p += group) {
			float v[4];
			for (int i = 0; i < n; i++)
				v[i] = clamp01(read_value(p + i * size, type, true));
			float r = 0, g = 0, b = 0, a = 1;
			switch (format) {
			case GL_RED: r = v[0]; break;
			case GL_GREEN: g = v[0]; break;
			case GL_BLUE: b = v[0]; break;
			case GL_ALPHA: a = v[0]; break;
			case GL_LUMINANCE: r = g = b = v[0]; break;
			case GL_LUMINANCE_ALPHA: r = g = b = v[0]; a = v[1]; break;
			case GL_RGB: r = v[0]; g = v[1]; b = v[2]; break;
			case GL_BGR_EXT: b = v[0]; g = v[1]; r = v[2]; break;
			case GL_RGBA: r = v[0]; g = v[1]; b = v[2]; a = v[3]; break;
			case GL_BGRA_EXT: b = v[0]; g = v[1]; r = v[2]; a = v[3]; break;
			}
			// What the internal format keeps of it
			switch (base) {
			case GL_RGB: a = 1; break;
			case GL_LUMINANCE: g = b = r; a = 1; break;
			case GL_LUMINANCE_ALPHA: g = b = r; break;
			case GL_ALPHA: r = g = b = 1; break;
			case GL_INTENSITY: g = b = a = r; break;
			}
			out[y * w + x] = (uint32)(a * 255 + 0.5f) << 24 | (uint32)(r * 255 + 0.5f) << 16
				| (uint32)(g * 255 + 0.5f) << 8 | (uint32)(b * 255 + 0.5f);
		}
	}
	return true;
}

int level_count(int w, int h)
{
	int n = 1;
	while ((w > 1 || h > 1) && n < MAX_LEVELS + 1) {
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		n++;
	}
	return n;
}

void tex_image(Context *c, const Arg *a)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const uint32 internal = a[2].u;
	const int w = (int32)a[3].u, h = (int32)a[4].u, border = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	const uint32 base = base_format(internal);
	if (target == GL_PROXY_TEXTURE_2D)
		return;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (base == 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0 || w > MAX_TEXTURE_SIZE || h > MAX_TEXTURE_SIZE) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (border != 0)
		Missing("texture borders");
	if (w == 0 || h == 0)
		return;

	Texture &t = bound_texture(c);
	const int w0 = w << level, h0 = h << level;
	if (level == 0 || !t.gpu) {
		if (!t.gpu || t.w != w0 || t.h != h0) {
			if (t.gpu)
				rave_gpu::TextureDelete(t.gpu);
			t.w = w0;
			t.h = h0;
			t.levels = level_count(w0, h0);
			t.gpu = rave_gpu::TextureNewLevels(w0, h0, t.levels);
			t.defined = 0;
		}
		if (level == 0) {
			t.base = base;
			t.internal = internal;
		}
	} else if (level >= t.levels || (t.w >> level ? t.w >> level : 1) != w || (t.h >> level ? t.h >> level : 1) != h) {
		Note("level %d is %dx%d, not of a %dx%d texture", level, w, h, t.w, t.h);
		return;
	}
	if (!t.gpu)
		return;
	t.defined |= 1u << level;

	std::vector<uint32> &image = c->pixels;
	if (pixels == 0 || !unpack_image(c, pixels, w, h, format, type, t.base, image))
		image.assign(w * h, 0);
	rave_gpu::TextureUpdateRect(t.gpu, level, 0, 0, w, h, &image[0]);
}

void tex_sub_image(Context *c, const Arg *a)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const int x = (int32)a[2].u, y = (int32)a[3].u, w = (int32)a[4].u, h = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	if (!t.gpu || level < 0 || level >= t.levels || !(t.defined & (1u << level))) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	const int lw = t.w >> level ? t.w >> level : 1, lh = t.h >> level ? t.h >> level : 1;
	if (x < 0 || y < 0 || w < 0 || h < 0 || x + w > lw || y + h > lh) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (w == 0 || h == 0 || pixels == 0)
		return;
	if (unpack_image(c, pixels, w, h, format, type, t.base, c->pixels))
		rave_gpu::TextureUpdateRect(t.gpu, level, x, y, w, h, &c->pixels[0]);
}

void tex_parameter(Context *c, uint32 target, uint32 pname, float value)
{
	if (target != GL_TEXTURE_2D) {
		if (target != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	const uint32 v = (uint32)value;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER: t.min_filter = v; break;
	case GL_TEXTURE_MAG_FILTER: t.mag_filter = v; break;
	case GL_TEXTURE_WRAP_S: t.wrap_s = v; break;
	case GL_TEXTURE_WRAP_T: t.wrap_t = v; break;
	case GL_TEXTURE_PRIORITY: t.priority = value; break;
	case GL_TEXTURE_BORDER_COLOR: break;
	default: set_error(c, GL_INVALID_ENUM); break;
	}
}

void delete_texture(Context *c, uint32 name)
{
	if (name == 0)
		return;
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	if (i == c->shared->textures.end())
		return;
	if (i->second.gpu)
		rave_gpu::TextureDelete(i->second.gpu);
	c->shared->textures.erase(i);
	for (std::set<Context *>::iterator k = c->shared->contexts.begin(); k != c->shared->contexts.end(); ++k)
		for (int u = 0; u < MAX_UNITS; u++)
			if ((*k)->a.tu[u].bound_2d == name)
				(*k)->a.tu[u].bound_2d = 0;
}


// --- Drawing state ---

uint32 blend_factor(uint32 f)
{
	switch (f) {
	case GL_ZERO: return rave_gpu::BF_ZERO;
	case GL_ONE: return rave_gpu::BF_ONE;
	case GL_SRC_COLOR: return rave_gpu::BF_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return rave_gpu::BF_ONE_MINUS_SRC_COLOR;
	case GL_SRC_ALPHA: return rave_gpu::BF_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return rave_gpu::BF_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return rave_gpu::BF_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return rave_gpu::BF_ONE_MINUS_DST_ALPHA;
	case GL_DST_COLOR: return rave_gpu::BF_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return rave_gpu::BF_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA_SATURATE: return rave_gpu::BF_SRC_ALPHA_SATURATE;
	}
	return rave_gpu::BF_ONE;
}

// OpenGL's comparison functions in the engine's numbering
uint32 compare_func(uint32 f)
{
	if (f == GL_NEVER)
		return 8;
	if (f > GL_NEVER && f <= GL_ALWAYS)
		return f - GL_NEVER;
	return 7;
}

// glStencilOp's operations in the engine's numbering, or -1 for one that
// OpenGL 1.1 does not have
int stencil_op(uint32 o)
{
	switch (o) {
	case GL_KEEP: return rave_gpu::SO_KEEP;
	case GL_ZERO: return rave_gpu::SO_ZERO;
	case GL_REPLACE: return rave_gpu::SO_REPLACE;
	case GL_INCR: return rave_gpu::SO_INCR;
	case GL_DECR: return rave_gpu::SO_DECR;
	case GL_INVERT: return rave_gpu::SO_INVERT;
	}
	return -1;
}

// The rectangle drawing is confined to, in the target's pixels (y down)
void set_scissor(Context *c, rave_gpu::State &s, bool viewport)
{
	int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h;		// OpenGL's way up
	if (viewport) {
		x0 = c->a.viewport[0]; y0 = c->a.viewport[1];
		x1 = x0 + c->a.viewport[2]; y1 = y0 + c->a.viewport[3];
	}
	if (c->a.scissor_test) {
		const int *b = c->a.scissor_box;
		if (b[0] > x0) x0 = b[0];
		if (b[1] > y0) y0 = b[1];
		if (b[0] + b[2] < x1) x1 = b[0] + b[2];
		if (b[1] + b[3] < y1) y1 = b[1] + b[3];
	}
	if (x1 < x0) x1 = x0;
	if (y1 < y0) y1 = y0;
	s.scissor = true;
	s.sx = x0;
	s.sy = c->h - y1;
	s.sw = x1 - x0;
	s.sh = y1 - y0;
}

// The texture a unit samples: its texture if the unit is enabled and the
// texture has a level to draw (an incomplete one draws nothing, as before)
const Texture *unit_texture(Context *c, int u)
{
	const TexUnit &t = c->a.tu[u];
	if (!t.texture_2d)
		return NULL;
	const Texture *x = find_texture(c, t.bound_2d);
	return x && x->gpu && (x->defined & 1) ? x : NULL;
}

// How a texture is sampled, in the engine's terms
void sampling(const Texture *t, uint8 &sample, bool &filter, uint8 &max_level)
{
	const bool mip = t->min_filter != GL_NEAREST && t->min_filter != GL_LINEAR;
	int levels = 0;
	if (mip)
		while (levels + 1 < t->levels && (t->defined & (2u << levels)))
			levels++;
	filter = t->mag_filter == GL_LINEAR;
	sample = rave_gpu::SAMPLE_GIVEN;
	if (t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= rave_gpu::SAMPLE_MIN_LINEAR;
	if (t->min_filter == GL_NEAREST_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_NEAREST)
		sample |= rave_gpu::SAMPLE_MIP_NEAREST;
	if (t->min_filter == GL_NEAREST_MIPMAP_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= rave_gpu::SAMPLE_MIP_LINEAR;
	if (t->wrap_s != GL_REPEAT)
		sample |= rave_gpu::SAMPLE_CLAMP_S;
	if (t->wrap_t != GL_REPEAT)
		sample |= rave_gpu::SAMPLE_CLAMP_T;
	max_level = (uint8)levels;
}

// The units the engine draws: the second only where its shaders sample it
int units_available()
{
	const int n = rave_gpu::TextureUnits();
	return n < MAX_UNITS ? n : MAX_UNITS;
}

// The state to draw with now. False if nothing would be drawn.
bool make_state(Context *c, rave_gpu::State &s, Env &env)
{
	const Attribs &a = c->a;
	if (a.alpha_test && a.alpha_func == GL_NEVER)
		return false;
	s.z_func = a.depth_test && c->format.depth ? compare_func(a.depth_func) : 0;
	s.z_write = a.depth_mask;
	s.stencil_test = a.stencil_test && c->stencil_ok;
	if (s.stencil_test) {
		s.stencil_func = (uint8)compare_func(a.stencil_func);
		s.stencil_mask = (uint8)a.stencil_value_mask;
		s.stencil_ref = (uint8)a.stencil_ref;	// Not masked: REPLACE stores it whole, and the compare masks it
		s.stencil_write = (uint8)a.stencil_writemask;
		s.stencil_fail = (uint8)stencil_op(a.stencil_fail);
		s.stencil_zfail = (uint8)stencil_op(a.stencil_zfail);
		s.stencil_zpass = (uint8)stencil_op(a.stencil_zpass);
	}
	if (a.blend) {
		s.src_factor = blend_factor(a.blend_src);
		s.dst_factor = blend_factor(a.blend_dst);
	} else {
		s.src_factor = rave_gpu::BF_ONE;
		s.dst_factor = rave_gpu::BF_ZERO;
	}
	s.color_mask_off = (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8);
	if (a.alpha_test && a.alpha_func != GL_ALWAYS) {
		s.alpha_func = compare_func(a.alpha_func);
		s.alpha_ref = clamp01(a.alpha_ref);
	}
	set_scissor(c, s, true);

	env.textured = env.kd_color = env.ks_color = env.alpha_one = false;
	env.fog = a.fog;
	for (int i = 0; i < 3; i++)
		env.fog_rgb[i] = clamp01(a.fog_color[i]);

	// Unit 1 is applied to what unit 0 made (or to the colour, if unit 0
	// draws nothing), in the shader: see rave.frag.hlsl
	if (a.tu[1].texture_2d && units_available() < 2)
		Missing("texture unit 1 (this build's Direct3D shaders have one sampler)");
	else if (const Texture *t1 = unit_texture(c, 1)) {
		s.texture1 = t1->gpu;
		sampling(t1, s.sample1, s.filter1, s.max_level1);
		switch (a.tu[1].env_mode) {
		case GL_REPLACE: s.env1 = 2; break;
		case GL_DECAL: s.env1 = 4; break;
		case GL_ADD: s.env1 = 3; break;
		case GL_BLEND:
			Missing("GL_BLEND texture environment on unit 1 (drawn as GL_MODULATE)");
			// Fall through
		default:
			s.env1 = 1;
			break;
		}
	}

	const Texture *t = unit_texture(c, 0);
	if (!t)
		return true;
	s.texture = t->gpu;
	sampling(t, s.sample, s.filter, s.max_level);

	env.textured = true;
	switch (a.tu[0].env_mode) {
	case GL_REPLACE:
		s.tex_op = t->base == GL_ALPHA ? 1 : 0;
		env.kd_color = t->base == GL_ALPHA;
		env.alpha_one = has_alpha(t->base);
		break;
	case GL_DECAL:
		s.tex_op = 4;
		break;
	case GL_ADD:
		s.tex_op = 3;
		env.ks_color = true;
		break;
	case GL_BLEND:
		Missing("GL_BLEND texture environment (drawn as GL_MODULATE)");
		// Fall through
	default:
		s.tex_op = 1;
		env.kd_color = true;
		break;
	}
	// Fog after texturing: the colour is scaled (bit 1) and highlighted (bit 2) by
	// what emit() gives, which holds the fog factor and the fog colour
	if (a.fog)
		s.tex_op |= 3;
	return true;
}


// --- Vertices ---


// Whether any of s, t, r and q is generated
bool texgen_on(const Context *c, int u)
{
	for (int i = 0; i < 4; i++)
		if (c->a.tu[u].texgen[i].on)
			return true;
	return false;
}

// Replaces the generated coordinates in tex (s, t, r, q) with the values
// glTexGen gives them, from the object coordinates pos and the object
// normal nrm. OpenGL 1.1, section 2.10. Sphere mapping gives s and t; a
// coordinate it is set for keeps its current value in r and q, which the
// spec does not define for it.
void gen_texcoords(Context *c, int u, const float *pos, const float *nrm, float *tex)
{
	const Attribs &a = c->a;
	const Matrix &mv = c->stacks[0].back();
	float eye[4];
	transform(mv, pos, eye);

	bool sphere = false;
	for (int i = 0; i < 2; i++)
		if (a.tu[u].texgen[i].on && a.tu[u].texgen[i].mode == GL_SPHERE_MAP)
			sphere = true;
	float s = 0, t = 0;
	if (sphere) {
		float n[3];
		gl_texgen::eye_normal(mv.m, nrm, n);
		gl_texgen::sphere_map(eye, n, s, t);
	}
	for (int i = 0; i < 4; i++) {
		const TexGen &g = a.tu[u].texgen[i];
		if (!g.on)
			continue;
		switch (g.mode) {
		case GL_OBJECT_LINEAR:
			tex[i] = gl_texgen::plane(g.object_plane, pos);
			break;
		case GL_EYE_LINEAR:
			tex[i] = gl_texgen::plane(g.eye_plane, eye);
			break;
		case GL_SPHERE_MAP:
			if (i == 0)
				tex[0] = s;
			else if (i == 1)
				tex[1] = t;
			break;
		}
	}
}

// A vertex's colour and the texture coordinates of both units. pos and nrm
// are the object coordinates and normal, for texture coordinate generation.
void vtx_attribs(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	for (int i = 0; i < 4; i++)
		v.col[i] = clamp01(col[i]);
	memcpy(v.bcol, v.col, sizeof(v.bcol));
	for (int u = 0; u < MAX_UNITS; u++) {
		float gen[4];
		const float *in = tex[u];
		if (texgen_on(c, u)) {
			memcpy(gen, tex[u], sizeof(gen));
			gen_texcoords(c, u, pos, nrm, gen);
			in = gen;
		}
		// s, t and q are interpolated across a primitive and divided at each
		// pixel. Engines that transform their own vertices give positions
		// already projected and 1/w in q, for textures in perspective.
		float *stq = u == 0 ? v.stq : v.st1;
		if (c->texture_identity[u]) {
			stq[0] = in[0];
			stq[1] = in[1];
			stq[2] = in[3];
		} else {
			float t[4];
			transform(c->stacks[2 + u].back(), in, t);
			stq[0] = t[0];
			stq[1] = t[1];
			stq[2] = t[3];
		}
	}
}

// The lit colours of a vertex at object position pos, with normal nrm, in
// place of cur, the colour it would have had (colour material tracks it)
void light_vtx(Context *c, const float *pos, const float *nrm, const float *cur, Vtx &v)
{
	const Matrix &mv = c->stacks[0].back();
	float e[4];
	transform(mv, pos, e);
	const float w = e[3] != 0 ? e[3] : 1;
	const float eye[3] = {e[0] / w, e[1] / w, e[2] / w};
	float n[3];
	light::transform_normal(mv.m, nrm, n, c->a.normalize);
	float front[4], back[4];
	light::vertex_colour(c->a.lit, eye, n, cur, front, back);
	memcpy(v.col, front, sizeof(v.col));
	memcpy(v.bcol, back, sizeof(v.bcol));
}

// A vertex from the current values and a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	transform(get_mvp(c), pos, v.c);
	float eye[4];
	transform(c->stacks[0].back(), pos, eye);
	v.ez = eye[2];
	vtx_attribs(c, pos, nrm, col, tex, v);
	if (c->a.lit.lighting)
		light_vtx(c, pos, nrm, col, v);
}

// Components of an array's element; false if the guest's memory is not there
bool read_array(const ArrayPtr &p, int i, float *out, bool normalize)
{
	const int size = type_size(p.type);
	const uint32 addr = p.ptr + (uint32)i * p.step();
	if (size == 0 || !readable(addr, p.size * size))
		return false;
	const uint8 *src = host_addr(addr);
	if (p.type == GL_FLOAT)
		for (int k = 0; k < p.size; k++)
			out[k] = bef(src + 4 * k);
	else
		for (int k = 0; k < p.size; k++)
			out[k] = read_value(src + k * size, p.type, normalize);
	return true;
}

// Element i of the enabled arrays; false if there is no vertex
bool array_element(Context *c, int i, Vtx &v, bool update_current)
{
	float col[4], tex[MAX_UNITS][4], nrm_a[4] = {0, 0, 0, 0};
	const float *colp = c->a.color, *nrmp = c->a.normal;
	const float *texp[MAX_UNITS];
	if (c->ca.color.on) {
		col[3] = 1;
		if (read_array(c->ca.color, i, col, true))
			colp = col;
	}
	for (int u = 0; u < MAX_UNITS; u++) {
		texp[u] = c->a.tu[u].texcoord;
		if (c->ca.texcoord[u].on) {
			tex[u][1] = tex[u][2] = 0;
			tex[u][3] = 1;
			if (read_array(c->ca.texcoord[u], i, tex[u], false))
				texp[u] = tex[u];
		}
	}
	// The normal is needed for texture coordinate generation and lighting,
	// and it is the current normal when update_current says so
	const bool gen = texgen_on(c, 0) || texgen_on(c, 1);
	if (c->ca.normal.on && (gen || c->a.lit.lighting || update_current)
		&& read_array(c->ca.normal, i, nrm_a, true))
		nrmp = nrm_a;
	if (update_current) {
		if (colp == col) {
			memcpy(c->a.color, col, sizeof(col));
			light::track_colour(c->a.lit, c->a.color);
		}
		for (int u = 0; u < MAX_UNITS; u++)
			if (texp[u] == tex[u])
				memcpy(c->a.tu[u].texcoord, tex[u], sizeof(tex[u]));
		if (nrmp == nrm_a)
			memcpy(c->a.normal, nrm_a, sizeof(nrm_a));
	}
	if (!c->ca.vertex.on)
		return false;

	// Positions of locked arrays are transformed once; texture coordinate
	// generation and lighting need the position itself, so it is read then
	float pos[4] = {0, 0, 0, 1};
	const int k = i - c->lock_first;
	const bool locked = c->lock_count && k >= 0 && k < c->lock_count;
	const bool stale = locked && c->lock_serial[k] != c->mvp_serial;
	if (!locked || stale || gen || c->a.lit.lighting) {
		if (!read_array(c->ca.vertex, i, pos, false))
			return false;
	}
	if (locked) {
		Vtx &cached = c->lock_cache[k];
		if (stale) {
			transform(get_mvp(c), pos, cached.c);
			float eye[4];
			transform(c->stacks[0].back(), pos, eye);
			cached.ez = eye[2];
			c->lock_serial[k] = c->mvp_serial;
		}
		memcpy(v.c, cached.c, sizeof(v.c));
		v.ez = cached.ez;
		vtx_attribs(c, pos, nrmp, colp, texp, v);
		if (c->a.lit.lighting)
			light_vtx(c, pos, nrmp, colp, v);
		return true;
	}

	make_vtx(c, pos, nrmp, colp, texp, v);
	return true;
}


// --- Primitives ---

// Vertices as glBegin's mode puts them together
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n)
{
	if (!c->target || n <= 0 || c->list_mode == GL_COMPILE)
		return;
	rave_gpu::State s;
	Env env;
	if (!make_state(c, s, env))
		return;
	user_planes(c->a, c->stacks[1].back(), env);
	c->as.out.clear();
	c->as.height = c->h;
	assemble(c->a, env, mode, v, n, c->as);
	if (!c->as.out.empty())
		rave_gpu::Draw(c->target, s, &c->as.out[0], (int)c->as.out.size());
}

void clear(Context *c, uint32 mask)
{
	if (mask & GL_ACCUM_BUFFER_BIT)
		Missing("the accumulation buffer");
	if (!c->target || c->list_mode == GL_COMPILE)
		return;
	const Attribs &a = c->a;
	const bool any_color = a.color_mask[0] || a.color_mask[1] || a.color_mask[2] || (a.color_mask[3] && c->format.alpha);
	const bool color = (mask & GL_COLOR_BUFFER_BIT) && any_color;
	const bool depth = (mask & GL_DEPTH_BUFFER_BIT) && c->format.depth && a.depth_mask;
	// The stencil clears to its clear value under the write mask
	const uint8 stencil_wmask = (uint8)a.stencil_writemask;
	const uint8 stencil_value = (uint8)a.clear_stencil;
	const bool stencil = (mask & GL_STENCIL_BUFFER_BIT) && c->stencil_ok && stencil_wmask != 0;
	if (!color && !depth && !stencil)
		return;

	rave_gpu::State s;
	set_scissor(c, s, false);
	const bool whole = s.sx <= 0 && s.sy <= 0 && s.sx + s.sw >= c->w && s.sy + s.sh >= c->h;
	const bool all_color = a.color_mask[0] && a.color_mask[1] && a.color_mask[2];
	float argb[4] = {c->format.alpha ? clamp01(a.clear_color[3]) : 1, clamp01(a.clear_color[0]),
		clamp01(a.clear_color[1]), clamp01(a.clear_color[2])};
	if (whole && (!color || all_color) && (!depth || a.clear_depth >= 1) && (!stencil || stencil_wmask == 0xff)) {
		rave_gpu::Clear(c->target, color, depth, argb, stencil, stencil_value);
		return;
	}

	// Part of the target, or not all of it: a rectangle that writes what is cleared
	s.z_func = depth ? 7 : 0;
	s.z_write = depth;
	s.src_factor = rave_gpu::BF_ONE;
	s.dst_factor = rave_gpu::BF_ZERO;
	s.color_mask_off = color ? (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8) : 0xf;
	if (stencil) {
		// Always passes, and replaces the stencil value where the write mask allows
		s.stencil_test = true;
		s.stencil_func = 7;
		s.stencil_ref = stencil_value;
		s.stencil_write = stencil_wmask;
		s.stencil_fail = s.stencil_zfail = s.stencil_zpass = rave_gpu::SO_REPLACE;
	}
	const float z = (float)(a.clear_depth < 0 ? 0 : a.clear_depth > 1 ? 1 : a.clear_depth);
	rave_gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	const float x0 = s.sx, y0 = s.sy, x1 = s.sx + s.sw, y1 = s.sy + s.sh;
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i]; q[i].y = ys[i]; q[i].z = z; q[i].inv_w = 1;
		q[i].r = argb[1]; q[i].g = argb[2]; q[i].b = argb[3]; q[i].a = argb[0];
		q[i].kr = q[i].kg = q[i].kb = 1;
	}
	const rave_gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	rave_gpu::Draw(c->target, s, tri, 6);
}


// --- Queries ---

// Whether a capability is on: GL_TEXTURE_2D is per unit
bool capability(const Context *c, uint32 cap)
{
	if (cap == GL_TEXTURE_2D)
		return c->a.tu[c->active_unit].texture_2d;
	return c->a.enabled.count(cap) != 0;
}

// Values of a glGet query, and whether they are colours (which glGetIntegerv
// scales). Returns how many, or 0 for a name we do not know.
int get_values(Context *c, uint32 pname, double *v, bool &is_color)
{
	const Format &f = c->format;
	const Attribs &a = c->a;
	const uint32 sbits = c->stencil_ok ? 0xff : 0;		// The stencil bits the target has
	const int color_bits = f.color == 16 ? 5 : 8;
	is_color = false;
	switch (pname) {
	case GL_MAX_TEXTURE_SIZE: v[0] = MAX_TEXTURE_SIZE; return 1;
	case GL_MAX_LIGHTS: v[0] = 8; return 1;
	case GL_FOG_MODE: v[0] = a.fog_mode; return 1;
	case GL_FOG_DENSITY: v[0] = a.fog_density; return 1;
	case GL_FOG_START: v[0] = a.fog_start; return 1;
	case GL_FOG_END: v[0] = a.fog_end; return 1;
	case GL_FOG_COLOR:
		for (int i = 0; i < 4; i++)
			v[i] = a.fog_color[i];
		is_color = true;
		return 4;
	case GL_MAX_CLIP_PLANES: v[0] = 6; return 1;
	case GL_MAX_EVAL_ORDER: v[0] = 8; return 1;
	case GL_MAX_LIST_NESTING: v[0] = 64; return 1;
	case GL_MAX_PIXEL_MAP_TABLE: v[0] = 256; return 1;
	case GL_MAX_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = STACK_DEPTH[0]; return 1;
	case GL_MAX_NAME_STACK_DEPTH: v[0] = 64; return 1;
	case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = STACK_DEPTH[1]; return 1;
	case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = STACK_DEPTH[2]; return 1;
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: v[0] = units_available(); return 1;
	case GL_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->active_unit; return 1;
	case GL_CLIENT_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->ca.client_unit; return 1;
	case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
	case GL_INDEX_BITS: v[0] = 0; return 1;
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = color_bits; return 1;
	case GL_ALPHA_BITS: v[0] = f.alpha; return 1;
	case GL_DEPTH_BITS: v[0] = f.depth; return 1;
	case GL_STENCIL_BITS: v[0] = c->stencil_ok ? f.stencil : 0; return 1;
	case GL_STENCIL_CLEAR_VALUE: v[0] = (uint8)a.clear_stencil & sbits; return 1;
	case GL_STENCIL_FUNC: v[0] = a.stencil_func; return 1;
	case GL_STENCIL_VALUE_MASK: v[0] = a.stencil_value_mask & sbits; return 1;
	case GL_STENCIL_REF: v[0] = a.stencil_ref; return 1;
	case GL_STENCIL_FAIL: v[0] = a.stencil_fail; return 1;
	case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = a.stencil_zfail; return 1;
	case GL_STENCIL_PASS_DEPTH_PASS: v[0] = a.stencil_zpass; return 1;
	case GL_STENCIL_WRITEMASK: v[0] = a.stencil_writemask & sbits; return 1;
	case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
		v[0] = 0; return 1;
	case GL_AUX_BUFFERS: v[0] = 0; return 1;
	case GL_RGBA_MODE: v[0] = 1; return 1;
	case GL_DOUBLEBUFFER: v[0] = f.double_buffer; return 1;
	case GL_STEREO: v[0] = 0; return 1;
	case GL_VIEWPORT: for (int i = 0; i < 4; i++) v[i] = a.viewport[i]; return 4;
	case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) v[i] = a.scissor_box[i]; return 4;
	case GL_DEPTH_RANGE: v[0] = a.depth_near; v[1] = a.depth_far; return 2;
	case GL_MATRIX_MODE: v[0] = GL_MODELVIEW + c->matrix_mode; return 1;
	case GL_MODELVIEW_MATRIX: case GL_PROJECTION_MATRIX: case GL_TEXTURE_MATRIX: {
		const Matrix &m = c->stacks[stack_index(c, pname - GL_MODELVIEW_MATRIX)].back();
		for (int i = 0; i < 16; i++)
			v[i] = m.m[i];
		return 16;
	}
	case GL_MODELVIEW_STACK_DEPTH: case GL_PROJECTION_STACK_DEPTH: case GL_TEXTURE_STACK_DEPTH:
		v[0] = (double)c->stacks[stack_index(c, pname - GL_MODELVIEW_STACK_DEPTH)].size(); return 1;
	case GL_CURRENT_COLOR: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.color[i]; return 4;
	case GL_CURRENT_TEXTURE_COORDS: for (int i = 0; i < 4; i++) v[i] = a.tu[c->active_unit].texcoord[i]; return 4;
	case GL_COLOR_CLEAR_VALUE: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.clear_color[i]; return 4;
	case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; i++) v[i] = a.color_mask[i]; return 4;
	case GL_DEPTH_CLEAR_VALUE: v[0] = a.clear_depth; return 1;
	case GL_DEPTH_FUNC: v[0] = a.depth_func; return 1;
	case GL_DEPTH_WRITEMASK: v[0] = a.depth_mask; return 1;
	case GL_BLEND_SRC: v[0] = a.blend_src; return 1;
	case GL_BLEND_DST: v[0] = a.blend_dst; return 1;
	case GL_ALPHA_TEST_FUNC: v[0] = a.alpha_func; return 1;
	case GL_ALPHA_TEST_REF: v[0] = a.alpha_ref; return 1;
	case GL_CULL_FACE_MODE: v[0] = a.cull_mode; return 1;
	case GL_FRONT_FACE: v[0] = a.front_face; return 1;
	case GL_SHADE_MODEL: v[0] = a.shade_model; return 1;
	case GL_POLYGON_MODE: v[0] = a.polygon_mode[0]; v[1] = a.polygon_mode[1]; return 2;
	case GL_POLYGON_OFFSET_FACTOR: v[0] = a.offset_factor; return 1;
	case GL_POLYGON_OFFSET_UNITS: v[0] = a.offset_units; return 1;
	case GL_LINE_WIDTH: v[0] = a.line_width; return 1;
	case GL_POINT_SIZE: v[0] = a.point_size; return 1;
	case GL_DRAW_BUFFER: v[0] = a.draw_buffer; return 1;
	case GL_READ_BUFFER: v[0] = a.read_buffer; return 1;
	case GL_TEXTURE_BINDING_2D: v[0] = a.tu[c->active_unit].bound_2d; return 1;
	case GL_TEXTURE_BINDING_1D: v[0] = 0; return 1;
	case GL_UNPACK_SWAP_BYTES: v[0] = c->ca.unpack_swap; return 1;
	case GL_UNPACK_LSB_FIRST: v[0] = c->ca.unpack_lsb; return 1;
	case GL_UNPACK_ALIGNMENT: v[0] = c->ca.unpack_alignment; return 1;
	case GL_UNPACK_ROW_LENGTH: v[0] = c->ca.unpack_row_length; return 1;
	case GL_UNPACK_SKIP_ROWS: v[0] = c->ca.unpack_skip_rows; return 1;
	case GL_UNPACK_SKIP_PIXELS: v[0] = c->ca.unpack_skip_pixels; return 1;
	case GL_PACK_SWAP_BYTES: v[0] = c->ca.pack_swap; return 1;
	case GL_PACK_LSB_FIRST: v[0] = c->ca.pack_lsb; return 1;
	case GL_PACK_ALIGNMENT: v[0] = c->ca.pack_alignment; return 1;
	case GL_PACK_ROW_LENGTH: v[0] = c->ca.pack_row_length; return 1;
	case GL_PACK_SKIP_ROWS: v[0] = c->ca.pack_skip_rows; return 1;
	case GL_PACK_SKIP_PIXELS: v[0] = c->ca.pack_skip_pixels; return 1;
	}
	// Capabilities read as booleans
	if (pname == GL_DEPTH_TEST || pname == GL_BLEND || pname == GL_ALPHA_TEST || pname == GL_CULL_FACE
		|| pname == GL_TEXTURE_2D || pname == GL_SCISSOR_TEST || pname == GL_LIGHTING || pname == GL_FOG
		|| pname == GL_STENCIL_TEST || pname == GL_POLYGON_OFFSET_FILL || (pname >= GL_VERTEX_ARRAY && pname <= GL_EDGE_FLAG_ARRAY)
		|| (pname >= GL_TEXTURE_GEN_S && pname <= GL_TEXTURE_GEN_Q)) {
		v[0] = capability(c, pname) ? 1 : 0;
		return 1;
	}
	return 0;
}

void get(Context *c, int f, uint32 pname, uint32 dst)
{
	double v[16];
	bool is_color;
	const int n = get_values(c, pname, v, is_color);
	if (n == 0) {
		Note("unknown query 0x%x", pname);
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (dst == 0 || !readable(dst, n * 8))
		return;
	for (int i = 0; i < n; i++) {
		if (f == F_glGetIntegerv) {
			int32 x = is_color ? (int32)(v[i] * 2147483647.0) : (int32)floor(v[i] + 0.5);
			WriteMacInt32(dst + 4 * i, x);
		} else if (f == F_glGetBooleanv)
			WriteMacInt8(dst + i, v[i] != 0);
		else if (f == F_glGetFloatv) {
			float x = (float)v[i];
			uint32 bits;
			memcpy(&bits, &x, 4);
			WriteMacInt32(dst + 4 * i, bits);
		} else {
			uint64 bits;
			memcpy(&bits, &v[i], 8);
			WriteMacInt32(dst + 8 * i, (uint32)(bits >> 32));
			WriteMacInt32(dst + 8 * i + 4, (uint32)bits);
		}
	}
}



// --- Lighting ---

// How many values a light parameter takes, 0 for a name it does not have
int light_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION:
		return 4;
	case GL_SPOT_DIRECTION:
		return 3;
	case GL_SPOT_EXPONENT: case GL_SPOT_CUTOFF: case GL_CONSTANT_ATTENUATION:
	case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		return 1;
	}
	return 0;
}

// How many values a material parameter takes; COLOR_INDEXES is accepted and not used
int material_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE:
		return 4;
	case GL_SHININESS:
		return 1;
	case GL_COLOR_INDEXES:
		return 3;
	}
	return 0;
}

// The values of a parameter call: n of them, floats, or integers (which are
// normalised when they are colours). False, with an error, if they are not in RAM.
bool read_params(Context *c, uint32 addr, int n, bool ints, bool colour, float *out)
{
	if (addr == 0 || !readable(addr, 4 * n)) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const uint8 *p = Mac2HostAddr(addr);
	for (int k = 0; k < n; k++)
		out[k] = ints ? read_value(p + 4 * k, GL_INT, colour) : bef(p + 4 * k);
	return true;
}

void copy4(float *dst, const float *src)
{
	memcpy(dst, src, 4 * sizeof(float));
}

// glLight: n is the number of values v holds, which must be the number pname takes
void light_param(Context *c, uint32 light, uint32 pname, const float *v, int n)
{
	if (light < GL_LIGHT0 || light >= GL_LIGHT0 + light::LIGHTS || light_count(pname) != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	light::Light &l = c->a.lit.light[light - GL_LIGHT0];
	const Matrix &mv = c->stacks[0].back();
	switch (pname) {
	case GL_AMBIENT: copy4(l.ambient, v); break;
	case GL_DIFFUSE: copy4(l.diffuse, v); break;
	case GL_SPECULAR: copy4(l.specular, v); break;
	case GL_POSITION:
		// Eye coordinates, as the modelview is now
		transform(mv, v, l.pos);
		break;
	case GL_SPOT_DIRECTION:
		light::transform_normal(mv.m, v, l.dir, true);
		break;
	case GL_SPOT_EXPONENT:
		if (v[0] < 0 || v[0] > 128) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.exponent = v[0];
		break;
	case GL_SPOT_CUTOFF:
		if ((v[0] < 0 || v[0] > 90) && v[0] != 180) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.cutoff = v[0];
		break;
	case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		if (v[0] < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		if (pname == GL_CONSTANT_ATTENUATION) l.kc = v[0];
		else if (pname == GL_LINEAR_ATTENUATION) l.kl = v[0];
		else l.kq = v[0];
		break;
	}
}

// glLightModel
void light_model_param(Context *c, uint32 pname, const float *v, int n)
{
	if (pname == GL_LIGHT_MODEL_AMBIENT) {
		if (n != 4) {
			set_error(c, GL_INVALID_ENUM);
			return;
		}
		copy4(c->a.lit.ambient, v);
	} else if ((pname == GL_LIGHT_MODEL_LOCAL_VIEWER || pname == GL_LIGHT_MODEL_TWO_SIDE) && n == 1) {
		if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
			c->a.lit.local_viewer = v[0] != 0;
		else
			c->a.lit.two_side = v[0] != 0;
	} else
		set_error(c, GL_INVALID_ENUM);
}

// glMaterial, for the faces given (GL_FRONT, GL_BACK or both)
void material_param(Context *c, uint32 face, uint32 pname, const float *v, int n)
{
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	const int count = material_count(pname);
	if (count != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_SHININESS && (v[0] < 0 || v[0] > 128)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	light::Material *m[2];
	int nm = 0;
	if (face != GL_BACK)
		m[nm++] = &c->a.lit.front;
	if (face != GL_FRONT)
		m[nm++] = &c->a.lit.back;
	for (int i = 0; i < nm; i++) {
		light::Material &mat = *m[i];
		switch (pname) {
		case GL_AMBIENT: copy4(mat.ambient, v); break;
		case GL_DIFFUSE: copy4(mat.diffuse, v); break;
		case GL_AMBIENT_AND_DIFFUSE: copy4(mat.ambient, v); copy4(mat.diffuse, v); break;
		case GL_SPECULAR: copy4(mat.specular, v); break;
		case GL_EMISSION: copy4(mat.emission, v); break;
		case GL_SHININESS: mat.shininess = v[0]; break;
		}
	}
}

// glColorMaterial: which faces and properties follow glColor while enabled
void color_material(Context *c, uint32 face, uint32 mode)
{
	light::State &l = c->a.lit;
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	int props;
	switch (mode) {
	case GL_AMBIENT: props = light::CM_AMBIENT; break;
	case GL_DIFFUSE: props = light::CM_DIFFUSE; break;
	case GL_SPECULAR: props = light::CM_SPECULAR; break;
	case GL_EMISSION: props = light::CM_EMISSION; break;
	case GL_AMBIENT_AND_DIFFUSE: props = light::CM_AMBIENT | light::CM_DIFFUSE; break;
	default:
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	l.cm_front = face != GL_BACK;
	l.cm_back = face != GL_FRONT;
	l.cm_props = props;
	light::track_colour(l, c->a.color);
}


// --- glFog ---

// One glFog value: the parameter's name, its float value, and the value as an
// enum (GL_FOG_MODE takes one)
void set_fog(Context *c, uint32 pname, float v, uint32 e)
{
	Attribs &st = c->a;
	switch (pname) {
	case GL_FOG_MODE:
		if (e == GL_LINEAR || e == GL_EXP || e == GL_EXP2)
			st.fog_mode = e;
		else
			set_error(c, GL_INVALID_ENUM);
		break;
	case GL_FOG_DENSITY: st.fog_density = v; break;
	case GL_FOG_START: st.fog_start = v; break;
	case GL_FOG_END: st.fog_end = v; break;
	case GL_FOG_INDEX: break;		// Colour index fog: this is RGBA only
	default: set_error(c, GL_INVALID_ENUM); break;	// Including GL_FOG_COLOR, which takes glFogfv
	}
}

// --- glEnable ---

void set_enabled(Context *c, uint32 cap, bool on)
{
	Attribs &a = c->a;
	if (cap == GL_TEXTURE_2D) {
		a.tu[c->active_unit].texture_2d = on;
		return;
	}
	if (on)
		a.enabled.insert(cap);
	else
		a.enabled.erase(cap);
	if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) {
		a.clip_on[cap - GL_CLIP_PLANE0] = on;
		return;
	}
	switch (cap) {
	case GL_DEPTH_TEST: a.depth_test = on; break;
	case GL_STENCIL_TEST: a.stencil_test = on; break;
	case GL_BLEND: a.blend = on; break;
	case GL_ALPHA_TEST: a.alpha_test = on; break;
	case GL_CULL_FACE: a.cull = on; break;
	case GL_SCISSOR_TEST: a.scissor_test = on; break;
	case GL_POLYGON_OFFSET_FILL: a.offset_fill = on; break;
	case GL_POLYGON_OFFSET_LINE: a.offset_line = on; break;
	case GL_POLYGON_OFFSET_POINT: a.offset_point = on; break;
	case GL_LIGHTING: a.lit.lighting = on; break;
	case GL_NORMALIZE: a.normalize = on; break;
	case GL_COLOR_MATERIAL:
		a.lit.colour_material = on;
		light::track_colour(a.lit, a.color);
		break;
	case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
		a.tu[c->active_unit].texgen[cap - GL_TEXTURE_GEN_S].on = on;
		break;
	case GL_FOG: a.fog = on; break;
	default:
		if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + light::LIGHTS) {
			a.lit.light[cap - GL_LIGHT0].on = on;
			break;
		}
		if (!on)
			break;
		if (cap == GL_TEXTURE_1D) Missing("1D textures");
		else if (cap == GL_COLOR_LOGIC_OP) Missing("logic ops");
		break;
	}
}

// --- glTexGen ---


// glTexGen{dfi} and glTexGen{dfi}v. An eye plane is taken through the
// inverse of the modelview matrix as it is now, as the spec says; a
// singular matrix leaves the plane as given.
void tex_gen(Context *c, int f, const Arg *a)
{
	const bool vec = f == F_glTexGendv || f == F_glTexGenfv || f == F_glTexGeniv;
	const bool dbl = f == F_glTexGend || f == F_glTexGendv;
	const bool integer = f == F_glTexGeni || f == F_glTexGeniv;
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)
		|| (!vec && pname != GL_TEXTURE_GEN_MODE)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	TexGen &g = c->a.tu[c->active_unit].texgen[coord - GL_S];
	const int n = pname == GL_TEXTURE_GEN_MODE ? 1 : 4;
	double v[4] = {0, 0, 0, 0};
	if (vec) {
		if (a[2].u == 0 || !readable(a[2].u, n * (dbl ? 8 : 4)))
			return;
		const uint8 *p = host_addr(a[2].u);
		for (int i = 0; i < n; i++)
			v[i] = dbl ? bed(p + 8 * i) : integer ? (double)(int32)be32(p + 4 * i) : (double)bef(p + 4 * i);
	} else
		v[0] = integer ? (double)(int32)a[2].u : a[2].d;

	if (pname == GL_TEXTURE_GEN_MODE) {
		const uint32 mode = (uint32)(int32)v[0];
		if (mode != GL_EYE_LINEAR && mode != GL_OBJECT_LINEAR && mode != GL_SPHERE_MAP)
			set_error(c, GL_INVALID_ENUM);
		else
			g.mode = mode;
		return;
	}
	float p[4];
	for (int i = 0; i < 4; i++)
		p[i] = (float)v[i];
	if (pname == GL_OBJECT_PLANE)
		memcpy(g.object_plane, p, sizeof(p));
	else {
		float inv[16];
		if (gl_texgen::invert(c->stacks[0].back().m, inv))
			gl_texgen::through_inverse(inv, p, g.eye_plane);
		else
			memcpy(g.eye_plane, p, sizeof(p));
	}
}

// glGetTexGen{dfi}v
void tex_gen_get(Context *c, int f, const Arg *a)
{
	const bool dbl = f == F_glGetTexGendv, integer = f == F_glGetTexGeniv;
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	const TexGen &g = c->a.tu[c->active_unit].texgen[coord - GL_S];
	double v[4] = {0, 0, 0, 0};
	int n = 1;
	if (pname == GL_TEXTURE_GEN_MODE)
		v[0] = g.mode;
	else {
		n = 4;
		for (int i = 0; i < 4; i++)
			v[i] = pname == GL_OBJECT_PLANE ? g.object_plane[i] : g.eye_plane[i];
	}
	if (a[2].u == 0 || !readable(a[2].u, n * (dbl ? 8 : 4)))
		return;
	for (int i = 0; i < n; i++) {
		if (dbl)
			write_double(a[2].u + 8 * i, v[i]);
		else if (integer)
			WriteMacInt32(a[2].u + 4 * i, (uint32)(int32)floor(v[i] + 0.5));
		else
			write_float(a[2].u + 4 * i, (float)v[i]);
	}
}

ArrayPtr *client_array(Context *c, uint32 array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return &c->ca.vertex;
	case GL_COLOR_ARRAY: return &c->ca.color;
	case GL_TEXTURE_COORD_ARRAY: return &c->ca.texcoord[c->ca.client_unit];
	case GL_NORMAL_ARRAY: return &c->ca.normal;
	}
	return NULL;
}


// --- The variants of glVertex, glColor and the rest ---

void parse_immediate()
{
	static const struct { const char *prefix; uint8 what; } kinds[] = {
		{"glVertex", IM_VERTEX}, {"glColor", IM_COLOR}, {"glTexCoord", IM_TEXCOORD}, {"glNormal", IM_NORMAL},
		{"glMultiTexCoord", IM_MULTITEXCOORD}, {"glRasterPos", IM_RASTERPOS}, {"glIndex", IM_INDEX}
	};
	for (int f = 0; f < F_COUNT; f++) {
		const char *name = names[f];
		for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			const size_t len = strlen(kinds[k].prefix);
			if (strncmp(name, kinds[k].prefix, len) != 0)
				continue;
			const char *p = name + len;
			Immediate im;
			im.what = kinds[k].what;
			if (*p >= '1' && *p <= '4')
				im.count = *p++ - '0';
			else if (im.what == IM_INDEX)
				im.count = 1;
			else
				break;						// glColorPointer and the like
			if (strncmp(p, "ub", 2) == 0) { im.type = GL_UNSIGNED_BYTE; p += 2; }
			else if (strncmp(p, "us", 2) == 0) { im.type = GL_UNSIGNED_SHORT; p += 2; }
			else if (strncmp(p, "ui", 2) == 0) { im.type = GL_UNSIGNED_INT; p += 2; }
			else if (*p == 'b') { im.type = GL_BYTE; p++; }
			else if (*p == 's') { im.type = GL_SHORT; p++; }
			else if (*p == 'i') { im.type = GL_INT; p++; }
			else if (*p == 'f') { im.type = GL_FLOAT; p++; }
			else if (*p == 'd') { im.type = GL_DOUBLE; p++; }
			else break;
			im.vector = *p == 'v';
			immediate[f] = im;
			break;
		}
	}
}

// The values of a call to one of them
int immediate_values(const Immediate &im, const Arg *a, float *v)
{
	const bool normalize = im.what == IM_COLOR || im.what == IM_NORMAL;
	if (im.vector) {
		const uint32 addr = a[0].u;
		const int size = type_size(im.type);
		if (addr == 0 || !readable(addr, im.count * size))
			return 0;
		const uint8 *p = host_addr(addr);
		for (int i = 0; i < im.count; i++)
			v[i] = read_value(p + i * size, im.type, normalize);
		return im.count;
	}
	for (int i = 0; i < im.count; i++) {
		const uint32 u = a[i].u;
		switch (im.type) {
		case GL_BYTE: { const int x = (int8)u; v[i] = normalize ? (2 * x + 1) / 255.0f : x; break; }
		case GL_UNSIGNED_BYTE: v[i] = normalize ? (u & 0xff) / 255.0f : (u & 0xff); break;
		case GL_SHORT: { const int x = (int16)u; v[i] = normalize ? (2 * x + 1) / 65535.0f : x; break; }
		case GL_UNSIGNED_SHORT: v[i] = normalize ? (u & 0xffff) / 65535.0f : (u & 0xffff); break;
		case GL_INT: v[i] = normalize ? (float)((2.0 * (int32)u + 1) / 4294967295.0) : (int32)u; break;
		case GL_UNSIGNED_INT: v[i] = normalize ? (float)(u / 4294967295.0) : u; break;
		default: v[i] = (float)a[i].d; break;
		}
	}
	return im.count;
}

void raster_pos(Context *c, const float *v);

void call_immediate(Context *c, int f, const Arg *a)
{
	const Immediate &im = immediate[f];
	float v[4] = {0, 0, 0, 1};
	switch (im.what) {
	case IM_VERTEX: {
		if (!immediate_values(im, a, v))
			return;
		if (!c->in_begin)
			return;
		Vtx x;
		const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
		make_vtx(c, v, c->a.normal, c->a.color, cur, x);
		c->prim.push_back(x);
		break;
	}
	case IM_COLOR:
		if (im.count == 3)
			v[3] = 1;
		if (immediate_values(im, a, v)) {
			memcpy(c->a.color, v, sizeof(v));
			light::track_colour(c->a.lit, c->a.color);
		}
		break;
	case IM_TEXCOORD:		// Unit 0, as ARB_multitexture has it
		if (immediate_values(im, a, v))
			memcpy(c->a.tu[0].texcoord, v, sizeof(v));
		break;
	case IM_MULTITEXCOORD:
		if (immediate_values(im, a + 1, v)) {
			const uint32 unit = a[0].u - GL_TEXTURE0_ARB;
			if (a[0].u >= GL_TEXTURE0_ARB && unit < (uint32)units_available())
				memcpy(c->a.tu[unit].texcoord, v, sizeof(v));
			else
				set_error(c, GL_INVALID_ENUM);
		}
		break;
	case IM_NORMAL:
		if (immediate_values(im, a, v))
			memcpy(c->a.normal, v, sizeof(c->a.normal));
		break;
	case IM_RASTERPOS:
		if (immediate_values(im, a, v))
			raster_pos(c, v);
		break;
	case IM_INDEX:
		break;
	}
}


// --- Display lists ---

// Calls that a display list does not keep: they act even while one is compiled
const int unlisted_calls[] = {
	F_glGetError, F_glGetString, F_glGetIntegerv, F_glGetBooleanv, F_glGetFloatv, F_glGetDoublev, F_glIsEnabled,
	F_glIsList, F_glIsTexture, F_glGenLists, F_glGenTextures, F_glDeleteLists, F_glDeleteTextures, F_glEndList,
	F_glFlush, F_glFinish, F_glVertexPointer, F_glColorPointer, F_glTexCoordPointer, F_glNormalPointer,
	F_glEnableClientState, F_glDisableClientState, F_glPixelStorei, F_glPixelStoref, F_glReadPixels,
	F_glAreTexturesResident, F_glGetTexParameterfv, F_glGetTexParameteriv, F_glGetTexEnvfv, F_glGetTexEnviv,
	F_glGetTexLevelParameteriv, F_glGetTexLevelParameterfv, F_glGetPointerv, F_glPushClientAttrib,
	F_glPopClientAttrib, F_glLockArraysEXT, F_glUnlockArraysEXT, F_glGetClipPlane, F_glGetLightfv,
	F_glGetLightiv, F_glGetMapdv, F_glGetMapfv, F_glGetMapiv, F_glGetMaterialfv, F_glGetMaterialiv,
	F_glGetPixelMapfv, F_glGetPixelMapuiv, F_glGetPixelMapusv, F_glGetPolygonStipple, F_glGetTexGendv,
	F_glGetTexGenfv, F_glGetTexGeniv, F_glGetTexImage, F_glFeedbackBuffer, F_glSelectBuffer, F_glRenderMode
};


// --- Display lists: recording ---

const int MAX_LIST_DEPTH = 64;						// glCallList inside glCallList, as GL_MAX_LIST_NESTING
const uint64 COPY_LIMIT = 16u << 20;				// Bytes in one copy of guest memory
const uint64 BLOB_LIMIT = 64u << 20;				// Bytes of copies in one list

// Bytes per name in glCallLists, for its type; 0 if the type is not one
int name_size(uint32 type)
{
	switch (type) {
	case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
	case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
	case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
	case GL_2_BYTES: return 2;
	case GL_3_BYTES: return 3;
	case GL_4_BYTES: return 4;
	}
	return 0;
}

// The bytes a pixel image takes from its address, skips included; 0 if it
// is not an image we read. Matches unpack_image's reads.
uint64 image_extent(const ClientAttribs &ca, int w, int h, uint32 format, uint32 type)
{
	const int n = format_components(format);
	const int size = type_size(type);
	if (n == 0 || size == 0 || type == GL_DOUBLE || w <= 0 || h <= 0)
		return 0;
	if (ca.unpack_skip_rows < 0 || ca.unpack_skip_pixels < 0)
		return 0;
	const int row_length = ca.unpack_row_length > 0 ? ca.unpack_row_length : w;
	const int group = n * size;
	const int align = ca.unpack_alignment;
	uint32 row_bytes = row_length * group;
	if (size < align)
		row_bytes = (row_bytes + align - 1) / align * align;
	return (uint64)ca.unpack_skip_rows * row_bytes + (uint64)ca.unpack_skip_pixels * group
		+ (uint64)(h - 1) * row_bytes + (uint64)w * group;
}

// A copy of size bytes of guest memory at addr, kept by the list: the
// address they have while it runs. 0 if they cannot be copied.
uint32 copy_guest(DisplayList &L, uint32 addr, uint64 size)
{
	if (size == 0 || size > COPY_LIMIT || L.blob.size() + size > BLOB_LIMIT || !in_ram(addr, (uint32)size))
		return 0;
	const uint32 at = (uint32)L.blob.size();
	const uint8 *src = Mac2HostAddr(addr);
	L.blob.insert(L.blob.end(), src, src + size);
	return BLOB_BASE + at;
}

// Keeps the array data of elements lo to hi (inclusive) of the enabled
// arrays, with the client state that says where they are
void snapshot_arrays(Context *c, DisplayList &L, Command &cmd, uint32 lo, uint32 hi)
{
	ClientAttribs s = c->ca;
	ArrayPtr *arrays[3 + MAX_UNITS] = {&s.vertex, &s.color, &s.texcoord[0], &s.texcoord[1], &s.normal};
	for (int k = 0; k < 3 + MAX_UNITS; k++) {
		ArrayPtr &p = *arrays[k];
		const uint32 size = type_size(p.type) * p.size;
		if (!p.on || size == 0)
			continue;
		const uint32 step = p.step();
		const uint64 span = (uint64)(hi - lo) * step + size;
		const uint32 at = copy_guest(L, p.ptr + lo * step, span);
		if (at)
			p.ptr = at - lo * step;		// Element i is at p.ptr + i * step, as before
	}
	cmd.snap = (int)L.snaps.size();
	L.snaps.push_back(s);
}

// Records one call of the list being made. Calls that read guest memory
// get copies of what they read.
void record(Context *c, int f, const Arg *a)
{
	DisplayList &L = *c->compiling;
	Command cmd;
	cmd.f = f;
	cmd.first = (uint32)L.args.size();
	cmd.snap = -1;
	for (int i = 0; i < nargs[f]; i++)
		L.args.push_back(a[i]);
	Arg *x = L.args.data() + cmd.first;	// Used before the next push_back only

	const Immediate &im = immediate[f];
	if (im.what != IM_NONE && im.what != IM_RASTERPOS && im.vector) {
		const int i = im.what == IM_MULTITEXCOORD ? 1 : 0;
		if (a[i].u)
			if (uint32 at = copy_guest(L, a[i].u, (uint64)im.count * type_size(im.type)))
				x[i].u = at;
	}

	switch (f) {
	case F_glLoadMatrixf: case F_glMultMatrixf:
		if (a[0].u)
			if (uint32 at = copy_guest(L, a[0].u, 64))
				x[0].u = at;
		break;
	case F_glLoadMatrixd: case F_glMultMatrixd:
		if (a[0].u)
			if (uint32 at = copy_guest(L, a[0].u, 128))
				x[0].u = at;
		break;
	case F_glTexParameterfv: case F_glTexParameteriv:
		if (a[2].u && a[1].u != GL_TEXTURE_BORDER_COLOR)
			if (uint32 at = copy_guest(L, a[2].u, 4))
				x[2].u = at;
		break;
	case F_glTexEnvfv: case F_glTexEnviv:
		if (a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, 16))
				x[2].u = at;
		break;
	case F_glTexGenfv: case F_glTexGeniv: case F_glTexGendv: {
		// As tex_gen reads them: one value for the mode, four for a plane
		const int n = a[1].u == GL_TEXTURE_GEN_MODE ? 1 : 4;
		if (a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, (uint64)n * (f == F_glTexGendv ? 8 : 4)))
				x[2].u = at;
		break;
	}
	case F_glClipPlane:
		if (a[1].u)
			if (uint32 at = copy_guest(L, a[1].u, 32))
				x[1].u = at;
		break;
	case F_glFogfv: case F_glFogiv:
		if (a[1].u)
			if (uint32 at = copy_guest(L, a[1].u, a[0].u == GL_FOG_COLOR ? 16 : 4))
				x[1].u = at;
		break;
	case F_glCallLists: {
		const int size = name_size(a[1].u);
		const int32 n = (int32)a[0].u;
		if (n > 0 && size > 0 && a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, (uint64)n * size))
				x[2].u = at;
		break;
	}
	case F_glDrawElements: {
		const int32 count = (int32)a[1].u;
		const uint32 type = a[2].u;
		const int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
		if (count <= 0 || size == 0 || a[3].u == 0 || (uint64)count * size > COPY_LIMIT || !in_ram(a[3].u, count * size))
			break;
		const uint8 *p = Mac2HostAddr(a[3].u);
		uint32 lo = 0xffffffff, hi = 0;
		for (int i = 0; i < count; i++) {
			const uint32 index = size == 1 ? p[i] : size == 2 ? be16(p + 2 * i) : be32(p + 4 * i);
			if (index < lo) lo = index;
			if (index > hi) hi = index;
		}
		const uint32 at = copy_guest(L, a[3].u, (uint64)count * size);
		if (!at)
			break;
		x[3].u = at;
		if (hi - lo < 0x100000)
			snapshot_arrays(c, L, cmd, lo, hi);
		break;
	}
	case F_glDrawArrays: {
		const int32 first = (int32)a[1].u, count = (int32)a[2].u;
		if (count > 0 && first >= 0)
			snapshot_arrays(c, L, cmd, first, first + count - 1);
		break;
	}
	case F_glArrayElement: {
		const int32 i = (int32)a[0].u;
		if (i >= 0)
			snapshot_arrays(c, L, cmd, i, i);
		break;
	}
	case F_glTexImage2D: case F_glTexSubImage2D: {
		// Width and height are 3 and 4 for glTexImage2D, 4 and 5 for glTexSubImage2D
		const int w = (int32)a[f == F_glTexImage2D ? 3 : 4].u, h = (int32)a[f == F_glTexImage2D ? 4 : 5].u;
		if (a[8].u == 0)
			break;
		const uint64 extent = image_extent(c->ca, w, h, a[6].u, a[7].u);
		if (uint32 at = copy_guest(L, a[8].u, extent)) {
			x[8].u = at;
			cmd.snap = (int)L.snaps.size();
			L.snaps.push_back(c->ca);
		}
		break;
	}
	default:
		break;
	}
	L.cmds.push_back(cmd);
}


// --- Display lists: running ---

// Runs the calls of a list, with its copies in place of the guest memory
void run_list(Context *c, const DisplayList &L)
{
	if (c->list_depth >= MAX_LIST_DEPTH) {
		Note("display lists nested more than %d deep", MAX_LIST_DEPTH);
		return;
	}
	uint8 *const saved_data = blob_data;
	const uint32 saved_size = blob_size;
	const uint32 saved_mode = c->list_mode;
	blob_data = const_cast<uint8 *>(L.blob.data());
	blob_size = (uint32)L.blob.size();
	c->list_mode = 0;					// Running is not making
	c->list_depth++;
	for (size_t i = 0; i < L.cmds.size(); i++) {
		const Command &cmd = L.cmds[i];
		const Arg *a = L.args.data() + cmd.first;
		if (cmd.snap < 0) {
			ContextCall(c, cmd.f, a);
			continue;
		}
		// The client state the array calls took when the list was made. Locking
		// only keeps transformed positions, so it is off for these.
		const ClientAttribs saved_ca = c->ca;
		const int saved_lock = c->lock_count;
		c->ca = L.snaps[cmd.snap];
		c->lock_count = 0;
		ContextCall(c, cmd.f, a);
		c->ca = saved_ca;
		c->lock_count = saved_lock;
	}
	c->list_depth--;
	c->list_mode = saved_mode;
	blob_data = saved_data;
	blob_size = saved_size;
}

void call_list(Context *c, uint32 name)
{
	const std::map<uint32, std::shared_ptr<DisplayList> >::iterator it = c->shared->lists.find(name);
	if (it == c->shared->lists.end())
		return;
	const std::shared_ptr<DisplayList> keep = it->second;	// Kept whatever the list does to the table
	run_list(c, *keep);
}

void call_lists(Context *c, const Arg *a)
{
	const int32 n = (int32)a[0].u;
	const uint32 type = a[1].u, addr = a[2].u;
	const int size = name_size(type);
	if (size == 0) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (n < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (n == 0)
		return;
	if ((uint64)n * size > COPY_LIMIT) {
		Note("glCallLists with %d names", n);
		return;
	}
	if (!readable(addr, n * size))
		return;
	// The names are read first: a list may change the memory they are in
	std::vector<uint32> names(n);
	const uint8 *p = host_addr(addr);
	for (int i = 0; i < n; i++) {
		const uint8 *q = p + i * size;
		uint32 v = 0;
		switch (type) {
		case GL_BYTE: v = (int8)q[0]; break;
		case GL_UNSIGNED_BYTE: v = q[0]; break;
		case GL_SHORT: v = (int16)be16(q); break;
		case GL_UNSIGNED_SHORT: v = be16(q); break;
		case GL_INT: case GL_UNSIGNED_INT: v = be32(q); break;
		case GL_FLOAT: v = (uint32)(int32)bef(q); break;
		case GL_2_BYTES: v = be16(q); break;
		case GL_3_BYTES: v = (uint32)q[0] << 16 | q[1] << 8 | q[2]; break;
		case GL_4_BYTES: v = be32(q); break;
		}
		names[i] = c->list_base + v;
	}
	for (int i = 0; i < n; i++)
		call_list(c, names[i]);
}

// glGenLists: range names not yet used, from next_list on
uint32 gen_lists(Context *c, int32 range)
{
	if (range < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (range == 0)
		return 0;
	Shared *s = c->shared;
	for (uint32 base = s->next_list, tries = 0; tries < 0x100000; base++, tries++) {
		bool unused = true;
		for (int32 k = 0; k < range && unused; k++)
			unused = !s->lists.count(base + k) && !s->reserved_lists.count(base + k);
		if (!unused)
			continue;
		for (int32 k = 0; k < range; k++)
			s->reserved_lists.insert(base + k);
		s->next_list = base + range;
		return base;
	}
	set_error(c, GL_OUT_OF_MEMORY);
	return 0;
}


// --- glReadPixels ---

void read_pixels(Context *c, const Arg *a)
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
	if (!rave_gpu::Finish(c->target, &pic[0]))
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
	if (!inside)
		return;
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
void draw_texture_rect(Context *c, const rave_gpu::State &s, float x0, float y0, float x1, float y1, float z,
	const float *col, const float *kd)
{
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	const float us[4] = {0, 1, 1, 0}, vs[4] = {0, 0, 1, 1};
	rave_gpu::Vertex q[4];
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
	const rave_gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	rave_gpu::Draw(c->target, s, tri, 6);
}

// glDrawPixels: the image becomes a texture, drawn over its zoomed
// rectangle from the raster position with the guest's blending, depth and
// alpha tests. Nearest sampling gives the pixels back unchanged.
void draw_pixels(Context *c, const Arg *a)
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

	void *tex = rave_gpu::TextureNew(w, h, &image[0]);
	if (!tex)
		return;
	rave_gpu::State s;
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
	rave_gpu::TextureDelete(tex);
}

// glBitmap: the bits become a texture of white pixels that are opaque where
// a bit is set. Each fragment is the raster colour with the raster alpha,
// so the guest's blending applies as it does to any fragment. Where a bit
// is clear the shader discards it, and the guest's alpha test is decided
// once here, as the raster alpha is the same for every fragment. The raster
// position then moves by (xmove, ymove), whether or not it is valid.
void draw_bitmap(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const float xorig = (float)a[2].d, yorig = (float)a[3].d, xmove = (float)a[4].d, ymove = (float)a[5].d;
	const uint32 bitmap = a[6].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (c->target && c->list_mode != GL_COMPILE && c->a.raster_valid && w > 0 && h > 0 && bitmap != 0) {
		if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
		const uint32 align = c->ca.unpack_alignment;
		const uint32 row_bytes = ((row_length + 7) / 8 + align - 1) / align * align;
		const int skip = c->ca.unpack_skip_pixels;
		const uint32 start = bitmap + c->ca.unpack_skip_rows * row_bytes;
		if (readable(start, (h - 1) * row_bytes + (skip + w + 7) / 8)) {
			rave_gpu::State s;
			Env env;
			if (make_state(c, s, env)) {
				// The guest's alpha test, on the raster alpha, decides the whole bitmap
				const float ra = c->a.raster_color[3];
				bool pass = true;
				switch (s.alpha_func) {
				case 1: pass = ra < s.alpha_ref; break;
				case 2: pass = ra == s.alpha_ref; break;
				case 3: pass = ra <= s.alpha_ref; break;
				case 4: pass = ra > s.alpha_ref; break;
				case 5: pass = ra != s.alpha_ref; break;
				case 6: pass = ra >= s.alpha_ref; break;
				case 8: pass = false; break;
				}
				if (pass) {
					std::vector<uint8> cov(w * h);
					gl_pixels::bitmap_unpack(Mac2HostAddr(start), w, h, row_bytes, skip, c->ca.unpack_lsb, &cov[0]);
					std::vector<uint32> image(w * h);
					for (int i = 0; i < w * h; i++)
						image[i] = cov[i] ? 0xffffffffu : 0x00ffffffu;
					void *tex = rave_gpu::TextureNew(w, h, &image[0]);
					if (tex) {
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
						rave_gpu::TextureDelete(tex);
					}
				}
			}
		}
	}
	c->a.raster_pos[0] += xmove;
	c->a.raster_pos[1] += ymove;
}

// --- Calls: context ---

uint32 on_GetError(Context *c, int, const Arg *)
{
	const uint32 e = c->error;
	c->error = GL_NO_ERROR;
	return e;
}

// Accepted and not acted on: where a feature is missing, enabling it says so
uint32 on_Nothing(Context *, int, const Arg *)
{
	return 0;
}

const CallEntry context_calls[] = {
	{F_glGetError, on_GetError},
	{F_glEdgeFlag, on_Nothing},
	{F_glEdgeFlagv, on_Nothing},
	{F_glHint, on_Nothing},
	{F_glFlush, on_Nothing},
	{F_glFinish, on_Nothing},
	{F_glClearAccum, on_Nothing},
	{F_glClearIndex, on_Nothing},
	{F_glPrioritizeTextures, on_Nothing},
	{F_glLineStipple, on_Nothing},
	{F_glPolygonStipple, on_Nothing},
	{F_glLogicOp, on_Nothing},
	{F_glIndexMask, on_Nothing},
	{F_glPixelTransferf, on_Nothing},
	{F_glPixelTransferi, on_Nothing},
	{F_glPixelMapfv, on_Nothing},
	{F_glPixelMapuiv, on_Nothing},
	{F_glPixelMapusv, on_Nothing},
	{F_glBlendColorEXT, on_Nothing},
	{F_glBlendEquationEXT, on_Nothing},
	{-1, NULL}
};

// --- Calls: query ---

uint32 on_Get(Context *c, int f, const Arg *a)
{
	get(c, f, a[0].u, a[1].u);
	return 0;
}

uint32 on_GetPointerv(Context *c, int, const Arg *a)
{
	uint32 p = 0;
	switch (a[0].u) {
	case GL_VERTEX_ARRAY_POINTER: p = c->ca.vertex.ptr; break;
	case GL_COLOR_ARRAY_POINTER: p = c->ca.color.ptr; break;
	case GL_TEXTURE_COORD_ARRAY_POINTER: p = c->ca.texcoord[c->ca.client_unit].ptr; break;
	case GL_NORMAL_ARRAY_POINTER: p = c->ca.normal.ptr; break;
	}
	if (a[1].u && readable(a[1].u, 4))
		WriteMacInt32(a[1].u, p);
	return 0;
}

const CallEntry query_calls[] = {
	{F_glGetIntegerv, on_Get},
	{F_glGetBooleanv, on_Get},
	{F_glGetFloatv, on_Get},
	{F_glGetDoublev, on_Get},
	{F_glGetPointerv, on_GetPointerv},
	{-1, NULL}
};

// --- Calls: vertex ---

uint32 on_Begin(Context *c, int, const Arg *a)
{
	if (a[0].u > GL_POLYGON) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	c->in_begin = true;
	c->prim_mode = a[0].u;
	c->prim.clear();
	return 0;
}

uint32 on_End(Context *c, int, const Arg *)
{
	if (!c->in_begin) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	c->in_begin = false;
	if (!c->prim.empty())
		draw_prims(c, c->prim_mode, &c->prim[0], (int)c->prim.size());
	return 0;
}

uint32 on_ArrayPointer(Context *c, int f, const Arg *a)
{
	ArrayPtr &p = f == F_glVertexPointer ? c->ca.vertex : f == F_glColorPointer ? c->ca.color
		: c->ca.texcoord[c->ca.client_unit];
	p.size = (int32)a[0].u;
	p.type = a[1].u;
	p.stride = (int32)a[2].u;
	p.ptr = a[3].u;
	if (p.size < 1 || p.size > 4 || type_size(p.type) == 0)
		set_error(c, GL_INVALID_VALUE);
	return 0;
}

uint32 on_NormalPointer(Context *c, int, const Arg *a)
{
	c->ca.normal.size = 3;
	c->ca.normal.type = a[0].u;
	c->ca.normal.stride = (int32)a[1].u;
	c->ca.normal.ptr = a[2].u;
	return 0;
}

uint32 on_ClientState(Context *c, int f, const Arg *a)
{
	ArrayPtr *p = client_array(c, a[0].u);
	if (p)
		p->on = f == F_glEnableClientState;
	if (f == F_glEnableClientState)
		c->a.enabled.insert(a[0].u);
	else
		c->a.enabled.erase(a[0].u);
	return 0;
}

uint32 on_ArrayElement(Context *c, int, const Arg *a)
{
	Vtx v;
	const bool ok = array_element(c, (int32)a[0].u, v, true);
	if (ok && c->in_begin)
		c->prim.push_back(v);
	return 0;
}

uint32 on_DrawArrays(Context *c, int, const Arg *a)
{
	const int first = (int32)a[1].u, count = (int32)a[2].u;
	if (count <= 0 || first < 0)
		return 0;
	c->verts.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++)
		if (array_element(c, first + i, c->verts[n], false))
			n++;
	draw_prims(c, a[0].u, &c->verts[0], n);
	return 0;
}

uint32 on_DrawElements(Context *c, int, const Arg *a)
{
	const uint32 mode = a[0].u, type = a[2].u, indices = a[3].u;
	const int count = (int32)a[1].u;
	const int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
	if (size == 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (count <= 0 || !readable(indices, count * size))
		return 0;
	const uint8 *p = host_addr(indices);
	std::vector<uint32> &idx = c->indices;
	idx.resize(count);
	uint32 lo = 0xffffffff, hi = 0;
	for (int i = 0; i < count; i++) {
		const uint32 index = size == 1 ? p[i] : size == 2 ? be16(p + 2 * i) : be32(p + 4 * i);
		idx[i] = index;
		if (index < lo) lo = index;
		if (index > hi) hi = index;
	}
	if (hi - lo >= 0x100000) {
		Note("glDrawElements indices from %u to %u", lo, hi);
		return 0;
	}
	// Each vertex once, however often it is used
	std::vector<int> &slot = c->slots;
	slot.assign(hi - lo + 1, -1);
	c->verts.resize(count);
	int n = 0;
	for (int i = 0; i < count; i++) {
		int &s = slot[idx[i] - lo];
		if (s == -2)
			continue;			// Not there
		if (s >= 0) {
			c->verts[n++] = c->verts[s];
			continue;
		}
		if (array_element(c, (int)idx[i], c->verts[n], false))
			s = n++;
		else
			s = -2;
	}
	draw_prims(c, mode, &c->verts[0], n);
	return 0;
}

uint32 on_InterleavedArrays(Context *c, int, const Arg *)
{
	Missing("glInterleavedArrays");
	return 0;
}

uint32 on_LockArraysEXT(Context *c, int, const Arg *a)
{
	const int first = (int32)a[0].u, count = (int32)a[1].u;
	if (first < 0 || count <= 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	c->lock_first = first;
	c->lock_count = count;
	c->lock_cache.resize(count);
	c->lock_serial.assign(count, 0);
	return 0;
}

uint32 on_UnlockArraysEXT(Context *c, int, const Arg *)
{
	c->lock_count = 0;
	return 0;
}

uint32 on_Rect(Context *c, int f, const Arg *a)
{
	const bool fl = f == F_glRectf || f == F_glRectd;
	float r[4];
	for (int i = 0; i < 4; i++)
		r[i] = fl ? (float)a[i].d : (float)(f == F_glRects ? (int16)a[i].u : (int32)a[i].u);
	Vtx v[4];
	const float xs[4] = {r[0], r[2], r[2], r[0]}, ys[4] = {r[1], r[1], r[3], r[3]};
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	for (int i = 0; i < 4; i++) {
		const float pos[4] = {xs[i], ys[i], 0, 1};
		make_vtx(c, pos, c->a.normal, c->a.color, cur, v[i]);
	}
	draw_prims(c, GL_POLYGON, v, 4);
	return 0;
}

const CallEntry vertex_calls[] = {
	{F_glBegin, on_Begin},
	{F_glEnd, on_End},
	{F_glVertexPointer, on_ArrayPointer},
	{F_glColorPointer, on_ArrayPointer},
	{F_glTexCoordPointer, on_ArrayPointer},
	{F_glNormalPointer, on_NormalPointer},
	{F_glEnableClientState, on_ClientState},
	{F_glDisableClientState, on_ClientState},
	{F_glArrayElement, on_ArrayElement},
	{F_glDrawArrays, on_DrawArrays},
	{F_glDrawElements, on_DrawElements},
	{F_glInterleavedArrays, on_InterleavedArrays},
	{F_glLockArraysEXT, on_LockArraysEXT},
	{F_glUnlockArraysEXT, on_UnlockArraysEXT},
	{F_glRectf, on_Rect},
	{F_glRectd, on_Rect},
	{F_glRecti, on_Rect},
	{F_glRects, on_Rect},
	{-1, NULL}
};

// --- Calls: transform ---

uint32 on_MatrixMode(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_MODELVIEW && a[0].u <= GL_TEXTURE)
		c->matrix_mode = a[0].u - GL_MODELVIEW;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

uint32 on_LoadIdentity(Context *c, int, const Arg *)
{
	current_matrix(c) = IDENTITY;
	matrix_changed(c);
	return 0;
}

uint32 on_LoadMatrix(Context *c, int f, const Arg *a)
{
	Matrix m;
	if (read_matrix(a[0].u, f == F_glLoadMatrixd, m)) {
		current_matrix(c) = m;
		matrix_changed(c);
	}
	return 0;
}

uint32 on_MultMatrix(Context *c, int f, const Arg *a)
{
	Matrix m;
	if (read_matrix(a[0].u, f == F_glMultMatrixd, m))
		mult_matrix(c, m);
	return 0;
}

uint32 on_PushMatrix(Context *c, int, const Arg *)
{
	std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
	if (s.size() >= STACK_DEPTH[c->matrix_mode])
		set_error(c, GL_STACK_OVERFLOW);
	else
		s.push_back(s.back());
	return 0;
}

uint32 on_PopMatrix(Context *c, int, const Arg *)
{
	std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
	if (s.size() <= 1)
		set_error(c, GL_STACK_UNDERFLOW);
	else {
		s.pop_back();
		matrix_changed(c);
	}
	return 0;
}

uint32 on_Translate(Context *c, int, const Arg *a)
{
	Matrix m = IDENTITY;
	m.m[12] = (float)a[0].d; m.m[13] = (float)a[1].d; m.m[14] = (float)a[2].d;
	mult_matrix(c, m);
	return 0;
}

uint32 on_Scale(Context *c, int, const Arg *a)
{
	Matrix m = IDENTITY;
	m.m[0] = (float)a[0].d; m.m[5] = (float)a[1].d; m.m[10] = (float)a[2].d;
	mult_matrix(c, m);
	return 0;
}

uint32 on_Rotate(Context *c, int, const Arg *a)
{
	double x = a[1].d, y = a[2].d, z = a[3].d;
	const double len = sqrt(x * x + y * y + z * z);
	if (len == 0)
		return 0;
	x /= len; y /= len; z /= len;
	const double r = a[0].d * M_PI / 180, s = sin(r), co = cos(r), t = 1 - co;
	Matrix m = IDENTITY;
	m.m[0] = (float)(x * x * t + co);     m.m[4] = (float)(x * y * t - z * s); m.m[8] = (float)(x * z * t + y * s);
	m.m[1] = (float)(y * x * t + z * s); m.m[5] = (float)(y * y * t + co);     m.m[9] = (float)(y * z * t - x * s);
	m.m[2] = (float)(x * z * t - y * s); m.m[6] = (float)(y * z * t + x * s); m.m[10] = (float)(z * z * t + co);
	mult_matrix(c, m);
	return 0;
}

uint32 on_OrthoFrustum(Context *c, int f, const Arg *a)
{
	const double l = a[0].d, r = a[1].d, b = a[2].d, t = a[3].d, n = a[4].d, fa = a[5].d;
	if (l == r || b == t || n == fa || (f == F_glFrustum && (n <= 0 || fa <= 0))) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	Matrix m = IDENTITY;
	if (f == F_glOrtho) {
		m.m[0] = (float)(2 / (r - l));
		m.m[5] = (float)(2 / (t - b));
		m.m[10] = (float)(-2 / (fa - n));
		m.m[12] = (float)(-(r + l) / (r - l));
		m.m[13] = (float)(-(t + b) / (t - b));
		m.m[14] = (float)(-(fa + n) / (fa - n));
	} else {
		m.m[0] = (float)(2 * n / (r - l));
		m.m[5] = (float)(2 * n / (t - b));
		m.m[8] = (float)((r + l) / (r - l));
		m.m[9] = (float)((t + b) / (t - b));
		m.m[10] = (float)(-(fa + n) / (fa - n));
		m.m[11] = -1;
		m.m[14] = (float)(-2 * fa * n / (fa - n));
		m.m[15] = 0;
	}
	mult_matrix(c, m);
	return 0;
}

const CallEntry transform_calls[] = {
	{F_glMatrixMode, on_MatrixMode},
	{F_glLoadIdentity, on_LoadIdentity},
	{F_glLoadMatrixf, on_LoadMatrix},
	{F_glLoadMatrixd, on_LoadMatrix},
	{F_glMultMatrixf, on_MultMatrix},
	{F_glMultMatrixd, on_MultMatrix},
	{F_glPushMatrix, on_PushMatrix},
	{F_glPopMatrix, on_PopMatrix},
	{F_glTranslatef, on_Translate},
	{F_glTranslated, on_Translate},
	{F_glScalef, on_Scale},
	{F_glScaled, on_Scale},
	{F_glRotatef, on_Rotate},
	{F_glRotated, on_Rotate},
	{F_glOrtho, on_OrthoFrustum},
	{F_glFrustum, on_OrthoFrustum},
	{-1, NULL}
};

// --- Calls: modes ---

uint32 on_Viewport(Context *c, int, const Arg *a)
{
	if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	for (int i = 0; i < 4; i++)
		c->a.viewport[i] = (int32)a[i].u;
	if (c->a.viewport[2] > 2048) c->a.viewport[2] = 2048;
	if (c->a.viewport[3] > 2048) c->a.viewport[3] = 2048;
	return 0;
}

uint32 on_DepthRange(Context *c, int, const Arg *a)
{
	c->a.depth_near = a[0].d < 0 ? 0 : a[0].d > 1 ? 1 : a[0].d;
	c->a.depth_far = a[1].d < 0 ? 0 : a[1].d > 1 ? 1 : a[1].d;
	return 0;
}

uint32 on_Scissor(Context *c, int, const Arg *a)
{
	if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	for (int i = 0; i < 4; i++)
		c->a.scissor_box[i] = (int32)a[i].u;
	return 0;
}

uint32 on_DrawBuffer(Context *c, int, const Arg *a)
{
	c->a.draw_buffer = a[0].u;
	return 0;
}

uint32 on_ReadBuffer(Context *c, int, const Arg *a)
{
	c->a.read_buffer = a[0].u;
	return 0;
}

uint32 on_ClipPlane(Context *c, int, const Arg *a)
{
	const uint32 i = a[0].u - GL_CLIP_PLANE0;
	if (i >= 6) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!readable(a[1].u, 32))
		return 0;
	const uint8 *src = host_addr(a[1].u);
	double eq[4];
	for (int k = 0; k < 4; k++)
		eq[k] = bed(src + 8 * k);
	// The equation is transformed by the inverse of the modelview matrix
	// now: p' = p M^-1. A singular M leaves it as given.
	Matrix minv;
	const bool ok = invert(c->stacks[0].back(), minv);
	for (int j = 0; j < 4; j++) {
		double s = 0;
		for (int k = 0; k < 4; k++)
			s += eq[k] * (ok ? minv.m[j * 4 + k] : (j == k ? 1 : 0));
		c->a.clip_plane[i][j] = (float)s;
	}
	return 0;
}

uint32 on_GetClipPlane(Context *c, int, const Arg *a)
{
	const uint32 i = a[0].u - GL_CLIP_PLANE0;
	if (i >= 6) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!readable(a[1].u, 32))
		return 0;
	for (int k = 0; k < 4; k++) {
		const double x = c->a.clip_plane[i][k];
		uint64 bits;
		memcpy(&bits, &x, 8);
		WriteMacInt32(a[1].u + 8 * k, (uint32)(bits >> 32));
		WriteMacInt32(a[1].u + 8 * k + 4, (uint32)bits);
	}
	return 0;
}

uint32 on_Enable(Context *c, int f, const Arg *a)
{
	set_enabled(c, a[0].u, f == F_glEnable);
	return 0;
}

uint32 on_IsEnabled(Context *c, int, const Arg *a)
{
	return capability(c, a[0].u) ? GL_TRUE : GL_FALSE;
}

uint32 on_DepthFunc(Context *c, int, const Arg *a)
{
	c->a.depth_func = a[0].u;
	return 0;
}

uint32 on_DepthMask(Context *c, int, const Arg *a)
{
	c->a.depth_mask = (a[0].u & 0xff) != 0;
	return 0;
}

uint32 on_StencilFunc(Context *c, int, const Arg *a)
{
	const uint32 func = a[0].u;
	if (func < GL_NEVER || func > GL_ALWAYS) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const int32 ref = (int32)a[1].u;
	c->a.stencil_func = func;
	c->a.stencil_ref = ref < 0 ? 0 : ref > 255 ? 255 : ref;
	c->a.stencil_value_mask = a[2].u;
	return 0;
}

uint32 on_StencilOp(Context *c, int, const Arg *a)
{
	if (stencil_op(a[0].u) < 0 || stencil_op(a[1].u) < 0 || stencil_op(a[2].u) < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	c->a.stencil_fail = a[0].u;
	c->a.stencil_zfail = a[1].u;
	c->a.stencil_zpass = a[2].u;
	return 0;
}

uint32 on_StencilMask(Context *c, int, const Arg *a)
{
	c->a.stencil_writemask = a[0].u;
	return 0;
}

uint32 on_BlendFunc(Context *c, int, const Arg *a)
{
	c->a.blend_src = a[0].u;
	c->a.blend_dst = a[1].u;
	return 0;
}

uint32 on_AlphaFunc(Context *c, int, const Arg *a)
{
	c->a.alpha_func = a[0].u;
	c->a.alpha_ref = (float)a[1].d;
	return 0;
}

uint32 on_Fog(Context *c, int f, const Arg *a)
{
	set_fog(c, a[0].u, f == F_glFogf ? (float)a[1].d : (float)(int32)a[1].u,
		f == F_glFogf ? (uint32)(int32)a[1].d : a[1].u);
	return 0;
}

uint32 on_Fogv(Context *c, int f, const Arg *a)
{
	// Colours and the other values come through a pointer
	const uint32 pname = a[0].u;
	const bool colour = pname == GL_FOG_COLOR;
	const int n = colour ? 4 : 1;
	if (a[1].u == 0 || !readable(a[1].u, 4 * n))
		return 0;
	const uint8 *p = host_addr(a[1].u);
	const uint32 type = f == F_glFogfv ? GL_FLOAT : GL_INT;
	float v[4];
	for (int i = 0; i < n; i++)
		v[i] = read_value(p + 4 * i, type, colour);
	if (colour) {
		for (int i = 0; i < 4; i++)
			c->a.fog_color[i] = clamp01(v[i]);
	} else
		set_fog(c, pname, v[0], (uint32)(int32)v[0]);
	return 0;
}

uint32 on_ColorMask(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.color_mask[i] = (a[i].u & 0xff) != 0;
	return 0;
}

uint32 on_CullFace(Context *c, int, const Arg *a)
{
	c->a.cull_mode = a[0].u;
	return 0;
}

uint32 on_FrontFace(Context *c, int, const Arg *a)
{
	c->a.front_face = a[0].u;
	return 0;
}

uint32 on_ShadeModel(Context *c, int, const Arg *a)
{
	c->a.shade_model = a[0].u;
	return 0;
}

uint32 on_PolygonMode(Context *c, int, const Arg *a)
{
	if (a[0].u == GL_FRONT || a[0].u == GL_FRONT_AND_BACK)
		c->a.polygon_mode[0] = a[1].u;
	if (a[0].u == GL_BACK || a[0].u == GL_FRONT_AND_BACK)
		c->a.polygon_mode[1] = a[1].u;
	return 0;
}

uint32 on_PolygonOffset(Context *c, int, const Arg *a)
{
	c->a.offset_factor = (float)a[0].d;
	c->a.offset_units = (float)a[1].d;
	return 0;
}

uint32 on_LineWidth(Context *c, int, const Arg *a)
{
	c->a.line_width = (float)a[0].d;
	return 0;
}

uint32 on_PointSize(Context *c, int, const Arg *a)
{
	c->a.point_size = (float)a[0].d;
	return 0;
}

uint32 on_ClearColor(Context *c, int, const Arg *a)
{
	for (int i = 0; i < 4; i++)
		c->a.clear_color[i] = (float)a[i].d;
	return 0;
}

uint32 on_ClearDepth(Context *c, int, const Arg *a)
{
	c->a.clear_depth = a[0].d;
	return 0;
}

uint32 on_ClearStencil(Context *c, int, const Arg *a)
{
	c->a.clear_stencil = (int32)a[0].u;
	return 0;
}

uint32 on_PushAttrib(Context *c, int, const Arg *a)
{
	if (c->attrib_stack.size() >= ATTRIB_DEPTH)
		set_error(c, GL_STACK_OVERFLOW);
	else
		c->attrib_stack.push_back(c->a);
	Missing("glPushAttrib (all state comes back, whatever the mask)");
	return 0;
}

uint32 on_PopAttrib(Context *c, int, const Arg *)
{
	if (c->attrib_stack.empty())
		set_error(c, GL_STACK_UNDERFLOW);
	else {
		c->a = c->attrib_stack.back();
		c->attrib_stack.pop_back();
	}
	return 0;
}

uint32 on_PushClientAttrib(Context *c, int, const Arg *)
{
	if (c->client_attrib_stack.size() >= ATTRIB_DEPTH)
		set_error(c, GL_STACK_OVERFLOW);
	else
		c->client_attrib_stack.push_back(c->ca);
	return 0;
}

uint32 on_PopClientAttrib(Context *c, int, const Arg *)
{
	if (c->client_attrib_stack.empty())
		set_error(c, GL_STACK_UNDERFLOW);
	else {
		c->ca = c->client_attrib_stack.back();
		c->client_attrib_stack.pop_back();
	}
	return 0;
}

const CallEntry modes_calls[] = {
	{F_glViewport, on_Viewport},
	{F_glDepthRange, on_DepthRange},
	{F_glScissor, on_Scissor},
	{F_glDrawBuffer, on_DrawBuffer},
	{F_glReadBuffer, on_ReadBuffer},
	{F_glClipPlane, on_ClipPlane},
	{F_glGetClipPlane, on_GetClipPlane},
	{F_glEnable, on_Enable},
	{F_glDisable, on_Enable},
	{F_glIsEnabled, on_IsEnabled},
	{F_glDepthFunc, on_DepthFunc},
	{F_glDepthMask, on_DepthMask},
	{F_glStencilFunc, on_StencilFunc},
	{F_glStencilOp, on_StencilOp},
	{F_glStencilMask, on_StencilMask},
	{F_glBlendFunc, on_BlendFunc},
	{F_glAlphaFunc, on_AlphaFunc},
	{F_glFogf, on_Fog},
	{F_glFogi, on_Fog},
	{F_glFogfv, on_Fogv},
	{F_glFogiv, on_Fogv},
	{F_glColorMask, on_ColorMask},
	{F_glCullFace, on_CullFace},
	{F_glFrontFace, on_FrontFace},
	{F_glShadeModel, on_ShadeModel},
	{F_glPolygonMode, on_PolygonMode},
	{F_glPolygonOffset, on_PolygonOffset},
	{F_glLineWidth, on_LineWidth},
	{F_glPointSize, on_PointSize},
	{F_glClearColor, on_ClearColor},
	{F_glClearDepth, on_ClearDepth},
	{F_glClearStencil, on_ClearStencil},
	{F_glPushAttrib, on_PushAttrib},
	{F_glPopAttrib, on_PopAttrib},
	{F_glPushClientAttrib, on_PushClientAttrib},
	{F_glPopClientAttrib, on_PopClientAttrib},
	{-1, NULL}
};

// --- Calls: draw ---

uint32 on_Clear(Context *c, int, const Arg *a)
{
	clear(c, a[0].u);
	return 0;
}

const CallEntry draw_calls[] = {
	{F_glClear, on_Clear},
	{-1, NULL}
};

// --- Calls: texture ---

uint32 on_GenTextures(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	if (n < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (a[1].u == 0 || !readable(a[1].u, n * 4))
		return 0;
	for (int i = 0; i < n; i++) {
		while (c->shared->textures.count(c->shared->next_texture))
			c->shared->next_texture++;
		WriteMacInt32(a[1].u + 4 * i, c->shared->next_texture++);
	}
	return 0;
}

uint32 on_DeleteTextures(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	if (n <= 0 || a[1].u == 0 || !readable(a[1].u, n * 4))
		return 0;
	for (int i = 0; i < n; i++)
		delete_texture(c, ReadMacInt32(a[1].u + 4 * i));
	return 0;
}

uint32 on_BindTexture(Context *c, int, const Arg *a)
{
	if (a[0].u == GL_TEXTURE_2D) {
		c->a.tu[c->active_unit].bound_2d = a[1].u;
		c->shared->textures[a[1].u];		// Made at its first binding
	} else if (a[0].u != GL_TEXTURE_1D)
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

uint32 on_IsTexture(Context *c, int, const Arg *a)
{
	return a[0].u && find_texture(c, a[0].u) ? GL_TRUE : GL_FALSE;
}

uint32 on_AreTexturesResident(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	if (n > 0 && a[2].u && readable(a[2].u, n))
		for (int i = 0; i < n; i++)
			WriteMacInt8(a[2].u + i, GL_TRUE);
	return GL_TRUE;
}

uint32 on_TexImage2D(Context *c, int, const Arg *a)
{
	tex_image(c, a);
	return 0;
}

uint32 on_TexSubImage2D(Context *c, int, const Arg *a)
{
	tex_sub_image(c, a);
	return 0;
}

uint32 on_Texture1D(Context *c, int, const Arg *)
{
	Missing("1D textures");
	return 0;
}

uint32 on_CopyTex(Context *c, int, const Arg *)
{
	Missing("copying to textures");
	return 0;
}

uint32 on_TexParameter(Context *c, int f, const Arg *a)
{
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterf ? (float)a[2].d : (float)(int32)a[2].u);
	return 0;
}

uint32 on_TexParameterv(Context *c, int f, const Arg *a)
{
	if (a[1].u == GL_TEXTURE_BORDER_COLOR || a[2].u == 0 || !readable(a[2].u, 4))
		return 0;
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterfv ? bef(host_addr(a[2].u)) : (float)(int32)ReadMacInt32(a[2].u));
	return 0;
}

uint32 on_GetTexParameterv(Context *c, int f, const Arg *a)
{
	const Texture &t = bound_texture(c);
	float v;
	switch (a[1].u) {
	case GL_TEXTURE_MIN_FILTER: v = t.min_filter; break;
	case GL_TEXTURE_MAG_FILTER: v = t.mag_filter; break;
	case GL_TEXTURE_WRAP_S: v = t.wrap_s; break;
	case GL_TEXTURE_WRAP_T: v = t.wrap_t; break;
	case GL_TEXTURE_PRIORITY: v = t.priority; break;
	case GL_TEXTURE_RESIDENT: v = 1; break;
	default: set_error(c, GL_INVALID_ENUM); return 0;
	}
	if (a[2].u && readable(a[2].u, 4)) {
		if (f == F_glGetTexParameterfv)
			write_float(a[2].u, v);
		else
			WriteMacInt32(a[2].u, (int32)v);
	}
	return 0;
}

uint32 on_GetTexLevelParameterv(Context *c, int f, const Arg *a)
{
	const Texture &t = bound_texture(c);
	const int level = (int32)a[1].u;
	int32 v = 0;
	const bool defined = a[0].u == GL_TEXTURE_2D && level >= 0 && level < 32 && (t.defined & (1u << level));
	switch (a[2].u) {
	case GL_TEXTURE_WIDTH: v = defined ? (t.w >> level ? t.w >> level : 1) : 0; break;
	case GL_TEXTURE_HEIGHT: v = defined ? (t.h >> level ? t.h >> level : 1) : 0; break;
	case GL_TEXTURE_INTERNAL_FORMAT: v = defined ? t.internal : 1; break;
	case GL_TEXTURE_BORDER: v = 0; break;
	default: set_error(c, GL_INVALID_ENUM); return 0;
	}
	if (a[0].u == GL_PROXY_TEXTURE_2D)
		Missing("proxy textures");
	if (a[3].u && readable(a[3].u, 4)) {
		if (f == F_glGetTexLevelParameterfv)
			write_float(a[3].u, (float)v);
		else
			WriteMacInt32(a[3].u, v);
	}
	return 0;
}

uint32 on_TexEnv(Context *c, int f, const Arg *a)
{
	if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_MODE)
		c->a.tu[c->active_unit].env_mode = f == F_glTexEnvf ? (uint32)a[2].d : a[2].u;
	return 0;
}

uint32 on_TexEnvv(Context *c, int f, const Arg *a)
{
	if (a[0].u != GL_TEXTURE_ENV || a[2].u == 0 || !readable(a[2].u, 16))
		return 0;
	const uint8 *p = host_addr(a[2].u);
	TexUnit &unit = c->a.tu[c->active_unit];
	if (a[1].u == GL_TEXTURE_ENV_MODE)
		unit.env_mode = f == F_glTexEnvfv ? (uint32)bef(p) : be32(p);
	else if (a[1].u == GL_TEXTURE_ENV_COLOR)
		for (int i = 0; i < 4; i++)
			unit.env_color[i] = f == F_glTexEnvfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0);
	return 0;
}

uint32 on_GetTexEnvv(Context *c, int f, const Arg *a)
{
	if (a[1].u == GL_TEXTURE_ENV_MODE && a[2].u && readable(a[2].u, 4)) {
		if (f == F_glGetTexEnvfv)
			write_float(a[2].u, (float)c->a.tu[c->active_unit].env_mode);
		else
			WriteMacInt32(a[2].u, c->a.tu[c->active_unit].env_mode);
	}
	return 0;
}

uint32 on_ActiveTextureARB(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available())
		c->active_unit = a[0].u - GL_TEXTURE0_ARB;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

uint32 on_ClientActiveTextureARB(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available())
		c->ca.client_unit = a[0].u - GL_TEXTURE0_ARB;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

const CallEntry texture_calls[] = {
	{F_glGenTextures, on_GenTextures},
	{F_glDeleteTextures, on_DeleteTextures},
	{F_glBindTexture, on_BindTexture},
	{F_glIsTexture, on_IsTexture},
	{F_glAreTexturesResident, on_AreTexturesResident},
	{F_glTexImage2D, on_TexImage2D},
	{F_glTexSubImage2D, on_TexSubImage2D},
	{F_glTexImage1D, on_Texture1D},
	{F_glTexSubImage1D, on_Texture1D},
	{F_glCopyTexImage1D, on_CopyTex},
	{F_glCopyTexImage2D, on_CopyTex},
	{F_glCopyTexSubImage1D, on_CopyTex},
	{F_glCopyTexSubImage2D, on_CopyTex},
	{F_glTexParameterf, on_TexParameter},
	{F_glTexParameteri, on_TexParameter},
	{F_glTexParameterfv, on_TexParameterv},
	{F_glTexParameteriv, on_TexParameterv},
	{F_glGetTexParameterfv, on_GetTexParameterv},
	{F_glGetTexParameteriv, on_GetTexParameterv},
	{F_glGetTexLevelParameterfv, on_GetTexLevelParameterv},
	{F_glGetTexLevelParameteriv, on_GetTexLevelParameterv},
	{F_glTexEnvf, on_TexEnv},
	{F_glTexEnvi, on_TexEnv},
	{F_glTexEnvfv, on_TexEnvv},
	{F_glTexEnviv, on_TexEnvv},
	{F_glGetTexEnvfv, on_GetTexEnvv},
	{F_glGetTexEnviv, on_GetTexEnvv},
	{F_glActiveTextureARB, on_ActiveTextureARB},
	{F_glClientActiveTextureARB, on_ClientActiveTextureARB},
	{-1, NULL}
};

// --- Calls: texgen ---

uint32 on_TexGen(Context *c, int f, const Arg *a)
{
	tex_gen(c, f, a);
	return 0;
}

uint32 on_GetTexGenv(Context *c, int f, const Arg *a)
{
	tex_gen_get(c, f, a);
	return 0;
}

const CallEntry texgen_calls[] = {
	{F_glTexGend, on_TexGen},
	{F_glTexGendv, on_TexGen},
	{F_glTexGenf, on_TexGen},
	{F_glTexGenfv, on_TexGen},
	{F_glTexGeni, on_TexGen},
	{F_glTexGeniv, on_TexGen},
	{F_glGetTexGendv, on_GetTexGenv},
	{F_glGetTexGenfv, on_GetTexGenv},
	{F_glGetTexGeniv, on_GetTexGenv},
	{-1, NULL}
};

// --- Calls: raster ---

uint32 on_PixelStore(Context *c, int f, const Arg *a)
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

uint32 on_ReadPixels(Context *c, int, const Arg *a)
{
	read_pixels(c, a);
	return 0;
}

uint32 on_DrawPixels(Context *c, int, const Arg *a)
{
	draw_pixels(c, a);
	return 0;
}

uint32 on_Bitmap(Context *c, int, const Arg *a)
{
	draw_bitmap(c, a);
	return 0;
}

uint32 on_PixelZoom(Context *c, int, const Arg *a)
{
	c->a.zoom[0] = (float)a[0].d;
	c->a.zoom[1] = (float)a[1].d;
	return 0;
}

uint32 on_CopyPixels(Context *c, int, const Arg *)
{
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

// --- Calls: lists ---

uint32 on_GenLists(Context *c, int, const Arg *a)
{
	return gen_lists(c, (int32)a[0].u);
}

uint32 on_NewList(Context *c, int, const Arg *a)
{
	if (c->list_mode || c->in_begin) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	if (a[0].u == 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (a[1].u != GL_COMPILE && a[1].u != GL_COMPILE_AND_EXECUTE) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	// A list being made is in the table at once, and so is a list it
	// replaces: the old one stays for the calls still running it
	c->compiling = std::make_shared<DisplayList>();
	c->shared->lists[a[0].u] = c->compiling;
	c->list_mode = a[1].u;
	return 0;
}

uint32 on_EndList(Context *c, int, const Arg *)
{
	if (!c->list_mode) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	c->list_mode = 0;
	c->compiling.reset();
	return 0;
}

uint32 on_CallList(Context *c, int, const Arg *a)
{
	call_list(c, a[0].u);
	return 0;
}

uint32 on_CallLists(Context *c, int, const Arg *a)
{
	call_lists(c, a);
	return 0;
}

uint32 on_IsList(Context *c, int, const Arg *a)
{
	return c->shared->lists.count(a[0].u) ? GL_TRUE : GL_FALSE;
}

uint32 on_DeleteLists(Context *c, int, const Arg *a)
{
	const int32 range = (int32)a[1].u;
	if (range < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	for (int32 k = 0; k < range; k++) {
		c->shared->lists.erase(a[0].u + k);
		c->shared->reserved_lists.erase(a[0].u + k);
	}
	return 0;
}

uint32 on_ListBase(Context *c, int, const Arg *a)
{
	c->list_base = a[0].u;
	return 0;
}

const CallEntry lists_calls[] = {
	{F_glGenLists, on_GenLists},
	{F_glNewList, on_NewList},
	{F_glEndList, on_EndList},
	{F_glCallList, on_CallList},
	{F_glCallLists, on_CallLists},
	{F_glIsList, on_IsList},
	{F_glDeleteLists, on_DeleteLists},
	{F_glListBase, on_ListBase},
	{-1, NULL}
};

// --- Calls: lighting ---

uint32 on_Light(Context *c, int f, const Arg *a)
{
	const float v = f == F_glLightf ? (float)a[2].d : (float)(int32)a[2].u;
	light_param(c, a[0].u, a[1].u, &v, 1);
	return 0;
}

uint32 on_Lightv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const int n = light_count(pname);
	float v[4];
	if (n == 0)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[2].u, n, f == F_glLightiv,
			pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR, v))
		light_param(c, a[0].u, pname, v, n);
	return 0;
}

uint32 on_LightModel(Context *c, int f, const Arg *a)
{
	const float v = f == F_glLightModelf ? (float)a[1].d : (float)(int32)a[1].u;
	light_model_param(c, a[0].u, &v, 1);
	return 0;
}

uint32 on_LightModelv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[0].u;
	const int n = pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1;
	float v[4];
	if (pname != GL_LIGHT_MODEL_AMBIENT && pname != GL_LIGHT_MODEL_LOCAL_VIEWER && pname != GL_LIGHT_MODEL_TWO_SIDE)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[1].u, n, f == F_glLightModeliv, n == 4, v))
		light_model_param(c, pname, v, n);
	return 0;
}

uint32 on_Material(Context *c, int f, const Arg *a)
{
	const float v = f == F_glMaterialf ? (float)a[2].d : (float)(int32)a[2].u;
	material_param(c, a[0].u, a[1].u, &v, 1);
	return 0;
}

uint32 on_Materialv(Context *c, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const int n = material_count(pname);
	float v[4];
	if (n == 0)
		set_error(c, GL_INVALID_ENUM);
	else if (read_params(c, a[2].u, n, f == F_glMaterialiv, n == 4, v))
		material_param(c, a[0].u, pname, v, n);
	return 0;
}

uint32 on_ColorMaterial(Context *c, int, const Arg *a)
{
	color_material(c, a[0].u, a[1].u);
	return 0;
}

const CallEntry lighting_calls[] = {
	{F_glLightf, on_Light},
	{F_glLighti, on_Light},
	{F_glLightfv, on_Lightv},
	{F_glLightiv, on_Lightv},
	{F_glLightModelf, on_LightModel},
	{F_glLightModeli, on_LightModel},
	{F_glLightModelfv, on_LightModelv},
	{F_glLightModeliv, on_LightModelv},
	{F_glMaterialf, on_Material},
	{F_glMateriali, on_Material},
	{F_glMaterialfv, on_Materialv},
	{F_glMaterialiv, on_Materialv},
	{F_glColorMaterial, on_ColorMaterial},
	{-1, NULL}
};

}	// namespace


/*
 *  Objects
 */

Shared *SharedNew()
{
	Shared *s = new Shared;
	s->textures[0] = Texture();
	return s;
}

void SharedDelete(Shared *s)
{
	if (s == NULL)
		return;
	for (std::map<uint32, Texture>::iterator i = s->textures.begin(); i != s->textures.end(); ++i)
		if (i->second.gpu)
			rave_gpu::TextureDelete(i->second.gpu);
	delete s;
}

namespace {

// Every call's handler, from the tables above, once
void make_handlers()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	parse_immediate();
	static const CallEntry *const tables[] = {
		context_calls, query_calls, vertex_calls, transform_calls, modes_calls, draw_calls, texture_calls,
		texgen_calls, raster_calls, lists_calls, lighting_calls
	};
	for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); t++)
		for (const CallEntry *e = tables[t]; e->f >= 0; e++) {
			if (handlers[e->f] || immediate[e->f].what != IM_NONE) {
				// Two handlers for one call: a mistake in the tables
				fprintf(stderr, "OpenGL: %s is in two tables\n", names[e->f]);
				abort();
			}
			handlers[e->f] = e->handler;
		}
	for (size_t i = 0; i < sizeof(unlisted_calls) / sizeof(unlisted_calls[0]); i++)
		unlisted[unlisted_calls[i]] = true;
}

}	// namespace

Context *ContextNew(Shared *s, const Format &f)
{
	make_handlers();
	Context *c = new Context;
	c->shared = s;
	c->format = f;
	for (size_t i = 0; i < sizeof(c->stacks) / sizeof(c->stacks[0]); i++)
		c->stacks[i].push_back(IDENTITY);
	c->a.draw_buffer = c->a.read_buffer = f.double_buffer ? GL_BACK : GL_FRONT;
	s->contexts.insert(c);
	return c;
}

void ContextDelete(Context *c)
{
	if (c == NULL)
		return;
	c->shared->contexts.erase(c);
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	delete c;
}

bool ContextSetSize(Context *c, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (w > 2048) w = 2048;
	if (h > 2048) h = 2048;
	if (!c->sized) {
		// The viewport and scissor box start as the first drawable's size
		c->a.viewport[2] = c->a.scissor_box[2] = w;
		c->a.viewport[3] = c->a.scissor_box[3] = h;
		c->sized = true;
	}
	if (c->target && c->w == w && c->h == h)
		return true;
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	c->w = w;
	c->h = h;
	c->stencil_ok = false;
	c->target = rave_gpu::TargetNew(w, h, c->format.stencil != 0);
	if (!c->target) {
		Missing("drawing without a GPU");
		return false;
	}
	// The stencil bits are there only if the target could have them
	c->stencil_ok = c->format.stencil != 0 && rave_gpu::TargetHasStencil(c->target);
	// Black, as a new drawable is; alpha one where there is no alpha
	const float black[4] = {1, 0, 0, 0};
	rave_gpu::Clear(c->target, true, true, black);
	return true;
}

void ContextGetSize(const Context *c, int &w, int &h)
{
	w = c->w;
	h = c->h;
}

bool ContextDrawsToFront(const Context *c)
{
	return !c->format.double_buffer || c->a.draw_buffer == GL_FRONT || c->a.draw_buffer == GL_FRONT_AND_BACK
		|| c->a.draw_buffer == GL_FRONT_LEFT;
}

bool ContextRead(Context *c, uint32 *pixels)
{
	return c->target && rave_gpu::Finish(c->target, pixels);
}

bool ContextReadLater(Context *c)
{
	return c->target && rave_gpu::FinishLater(c->target);
}

const uint32 *ContextReadMap(Context *c)
{
	return c->target ? rave_gpu::FinishMap(c->target) : NULL;
}

void ContextReadUnmap(Context *c)
{
	if (c->target)
		rave_gpu::FinishUnmap(c->target);
}


/*
 *  A call
 */

uint32 ContextCall(Context *c, int f, const Arg *a)
{
	if (f < 0 || f >= F_COUNT)
		return 0;
	// A call made while a list is made is kept in it. Under GL_COMPILE it
	// does nothing else; under GL_COMPILE_AND_EXECUTE it goes on to run.
	if (c->list_mode && !unlisted[f] && f != F_glNewList) {
		record(c, f, a);
		if (c->list_mode == GL_COMPILE)
			return 0;
	}
	// The variants of glVertex, glColor and the rest: most of the calls made
	if (immediate[f].what != IM_NONE) {
		call_immediate(c, f, a);
		return 0;
	}
	if (const Handler h = handlers[f])
		return h(c, f, a);
	Missing(names[f]);
	return 0;
}

}	// namespace gl
