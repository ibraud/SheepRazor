/*
 *  gl_texture.cpp - Texture objects, their images and the texture environment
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
 *  A texture's levels go to the GPU as they are given, as 0xAARRGGBB in the
 *  texture's base format. One of the files here that call the GPU.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

// --- Textures ---

Texture *find_texture(Context *c, uint32 name)
{
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	return i == c->shared->textures.end() ? NULL : &i->second;
}

static Texture &bound_texture(Context *c)
{
	return c->shared->textures[c->a.tu[c->active_unit].bound_2d];
}

// The base format of an internal format, or 0 for one that is not
static uint32 base_format(uint32 internal)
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

static int format_components(uint32 format)
{
	switch (format) {
	case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
	case GL_LUMINANCE_ALPHA: return 2;
	case GL_RGB: case GL_BGR_EXT: return 3;
	case GL_RGBA: case GL_BGRA_EXT: return 4;
	}
	return 0;
}

// How an image of a format and type lies in memory under the pixel storage.
// False for a format or type we do not read.
bool image_rows(const ClientAttribs &ca, int w, uint32 format, uint32 type, ImageRows &r)
{
	r.components = format_components(format);
	r.size = type_size(type);
	if (r.components == 0 || r.size == 0 || type == GL_DOUBLE)
		return false;
	const int row_length = ca.unpack_row_length > 0 ? ca.unpack_row_length : w;
	const int align = ca.unpack_alignment;
	r.group = r.components * r.size;
	r.row_bytes = row_length * r.group;
	if (r.size < align)
		r.row_bytes = (r.row_bytes + align - 1) / align * align;
	return true;
}

// One pixel of an image, its values v already 0 to 1, as 0xAARRGGBB with
// what the texture's base format keeps of it
static inline uint32 texel(const float *v, uint32 format, uint32 base)
{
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
	switch (base) {
	case GL_RGB: a = 1; break;
	case GL_LUMINANCE: g = b = r; a = 1; break;
	case GL_LUMINANCE_ALPHA: g = b = r; break;
	case GL_ALPHA: r = g = b = 1; break;
	case GL_INTENSITY: g = b = a = r; break;
	}
	return (uint32)(a * 255 + 0.5f) << 24 | (uint32)(r * 255 + 0.5f) << 16
		| (uint32)(g * 255 + 0.5f) << 8 | (uint32)(b * 255 + 0.5f);
}

// The guest's image as 0xAARRGGBB in the texture's base format. False if
// we cannot read it.
static bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	ImageRows rows;
	if (!image_rows(c->ca, w, format, type, rows)) {
		Missing("a texture image format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return false;
	}
	const int n = rows.components, size = rows.size, group = rows.group;
	const uint32 row_bytes = rows.row_bytes;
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
			out[y * w + x] = texel(v, format, base);
		}
	}
	return true;
}

// The width or height of a level, from that of level 0
static int level_size(int size0, int level)
{
	return size0 >> level ? size0 >> level : 1;
}

static int level_count(int w, int h)
{
	int n = 1;
	while ((w > 1 || h > 1) && n < MAX_LEVELS + 1) {
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		n++;
	}
	return n;
}

static void tex_image(Context *c, const Arg *a)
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
				gpu::TextureDelete(t.gpu);
			t.w = w0;
			t.h = h0;
			t.levels = level_count(w0, h0);
			t.gpu = gpu::TextureNewLevels(w0, h0, t.levels);
			t.defined = 0;
		}
		if (level == 0) {
			t.base = base;
			t.internal = internal;
		}
	} else if (level >= t.levels || level_size(t.w, level) != w || level_size(t.h, level) != h) {
		Note("level %d is %dx%d, not of a %dx%d texture", level, w, h, t.w, t.h);
		return;
	}
	if (!t.gpu)
		return;
	t.defined |= 1u << level;

	std::vector<uint32> &image = c->pixels;
	if (pixels == 0 || !unpack_image(c, pixels, w, h, format, type, t.base, image))
		image.assign(w * h, 0);
	gpu::TextureUpdateRect(t.gpu, level, 0, 0, w, h, &image[0]);
}

static void tex_sub_image(Context *c, const Arg *a)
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
	const int lw = level_size(t.w, level), lh = level_size(t.h, level);
	if (x < 0 || y < 0 || w < 0 || h < 0 || x + w > lw || y + h > lh) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (w == 0 || h == 0 || pixels == 0)
		return;
	if (unpack_image(c, pixels, w, h, format, type, t.base, c->pixels))
		gpu::TextureUpdateRect(t.gpu, level, x, y, w, h, &c->pixels[0]);
}

static void tex_parameter(Context *c, uint32 target, uint32 pname, float value)
{
	if (target != GL_TEXTURE_2D) {
		if (target != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	const uint32 v = (uint32)value;
	// The values Apple's renderer takes: the filters of OpenGL 1.1, and of
	// the wrap modes GL_CLAMP, GL_REPEAT and GL_CLAMP_TO_EDGE only
	const bool wrap_ok = v == GL_CLAMP || v == GL_REPEAT || v == GL_CLAMP_TO_EDGE;
	const bool mag_ok = v == GL_NEAREST || v == GL_LINEAR;
	bool ok = true;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER:
		ok = mag_ok || (v >= GL_NEAREST_MIPMAP_NEAREST && v <= GL_LINEAR_MIPMAP_LINEAR);
		if (ok) t.min_filter = v;
		break;
	case GL_TEXTURE_MAG_FILTER: ok = mag_ok; if (ok) t.mag_filter = v; break;
	case GL_TEXTURE_WRAP_S: ok = wrap_ok; if (ok) t.wrap_s = v; break;
	case GL_TEXTURE_WRAP_T: ok = wrap_ok; if (ok) t.wrap_t = v; break;
	case GL_TEXTURE_PRIORITY: t.priority = clamp01(value); break;
	case GL_TEXTURE_BORDER_COLOR: break;		// Takes the calls with a pointer
	case GL_TEXTURE_MAX_ANISOTROPY_EXT: break;	// Taken without an error, as Apple's does, and not used
	default: ok = false; break;
	}
	if (!ok)
		set_error(c, GL_INVALID_ENUM);
}

static void delete_texture(Context *c, uint32 name)
{
	if (name == 0)
		return;
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	if (i == c->shared->textures.end())
		return;
	if (i->second.gpu)
		gpu::TextureDelete(i->second.gpu);
	c->shared->textures.erase(i);
	for (std::set<Context *>::iterator k = c->shared->contexts.begin(); k != c->shared->contexts.end(); ++k)
		for (int u = 0; u < MAX_UNITS; u++)
			if ((*k)->a.tu[u].bound_2d == name)
				(*k)->a.tu[u].bound_2d = 0;
}

static uint32 on_GenTextures(Context *c, int, const Arg *a)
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

static uint32 on_DeleteTextures(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	if (n <= 0 || a[1].u == 0 || !readable(a[1].u, n * 4))
		return 0;
	for (int i = 0; i < n; i++)
		delete_texture(c, ReadMacInt32(a[1].u + 4 * i));
	return 0;
}

static uint32 on_BindTexture(Context *c, int, const Arg *a)
{
	if (a[0].u == GL_TEXTURE_2D) {
		c->a.tu[c->active_unit].bound_2d = a[1].u;
		c->shared->textures[a[1].u];		// Made at its first binding
	} else if (a[0].u != GL_TEXTURE_1D)
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

static uint32 on_IsTexture(Context *c, int, const Arg *a)
{
	return a[0].u && find_texture(c, a[0].u) ? GL_TRUE : GL_FALSE;
}

static uint32 on_AreTexturesResident(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	if (n > 0 && a[2].u && readable(a[2].u, n))
		for (int i = 0; i < n; i++)
			WriteMacInt8(a[2].u + i, GL_TRUE);
	return GL_TRUE;
}

static uint32 on_TexImage2D(Context *c, int, const Arg *a)
{
	tex_image(c, a);
	return 0;
}

static uint32 on_TexSubImage2D(Context *c, int, const Arg *a)
{
	tex_sub_image(c, a);
	return 0;
}

static uint32 on_Texture1D(Context *c, int, const Arg *)
{
	Missing("1D textures");
	return 0;
}

static uint32 on_CopyTex(Context *c, int, const Arg *)
{
	Missing("copying to textures");
	return 0;
}

static uint32 on_TexParameter(Context *c, int f, const Arg *a)
{
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterf ? (float)a[2].d : (float)(int32)a[2].u);
	return 0;
}

static uint32 on_TexParameterv(Context *c, int f, const Arg *a)
{
	if (a[1].u == GL_TEXTURE_BORDER_COLOR && a[0].u == GL_TEXTURE_2D && a[2].u && readable(a[2].u, 16)) {
		// Kept, clamped, and given back. No wrap mode draws it: see sampling() in gl_draw.cpp.
		Texture &t = bound_texture(c);
		for (int i = 0; i < 4; i++)
			t.border_color[i] = clamp01(read_value(host_addr(a[2].u) + 4 * i, f == F_glTexParameterfv ? GL_FLOAT : GL_INT, true));
		return 0;
	}
	if (a[1].u == GL_TEXTURE_BORDER_COLOR || a[2].u == 0 || !readable(a[2].u, 4))
		return 0;
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterfv ? bef(host_addr(a[2].u)) : (float)(int32)ReadMacInt32(a[2].u));
	return 0;
}

static uint32 on_GetTexParameterv(Context *c, int f, const Arg *a)
{
	const Texture &t = bound_texture(c);
	float v;
	if (a[1].u == GL_TEXTURE_BORDER_COLOR) {
		if (a[2].u && readable(a[2].u, 16))
			for (int i = 0; i < 4; i++) {
				if (f == F_glGetTexParameterfv)
					write_float(a[2].u + 4 * i, t.border_color[i]);
				else
					WriteMacInt32(a[2].u + 4 * i, (int32)(t.border_color[i] * 2147483647.0));
			}
		return 0;
	}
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

static uint32 on_GetTexLevelParameterv(Context *c, int f, const Arg *a)
{
	const Texture &t = bound_texture(c);
	const int level = (int32)a[1].u;
	int32 v = 0;
	const bool defined = a[0].u == GL_TEXTURE_2D && level >= 0 && level < 32 && (t.defined & (1u << level));
	switch (a[2].u) {
	case GL_TEXTURE_WIDTH: v = defined ? level_size(t.w, level) : 0; break;
	case GL_TEXTURE_HEIGHT: v = defined ? level_size(t.h, level) : 0; break;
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

// The texture environments Apple's renderer takes. GL_COMBINE_EXT is one of
// them, though it names no extension for it and takes none of its
// parameters; it is drawn as the extension's defaults are, GL_MODULATE.
static bool env_mode_ok(uint32 m)
{
	return m == GL_MODULATE || m == GL_DECAL || m == GL_BLEND || m == GL_REPLACE || m == GL_ADD || m == GL_COMBINE_EXT;
}

// One value of glTexEnv: the mode, or GL_EXT_texture_lod_bias's bias (any
// number: Apple's does not limit it)
// A parameter of GL_EXT_texture_env_combine: GL_COMBINE_RGB_EXT to
// GL_RGB_SCALE_EXT, the sources and operands, and GL_ALPHA_SCALE
static bool combine_param(uint32 pname)
{
	return (pname >= 0x8571 && pname <= 0x8573) || (pname >= 0x8580 && pname <= 0x8582) || (pname >= 0x8588 && pname <= 0x858a)
		|| (pname >= 0x8590 && pname <= 0x8592) || (pname >= 0x8598 && pname <= 0x859a) || pname == 0x0d1c;
}

static void tex_env(Context *c, uint32 target, uint32 pname, float value, uint32 e)
{
	TexUnit &unit = c->a.tu[c->active_unit];
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE && env_mode_ok(e))
		unit.env_mode = e;
	else if (target == GL_TEXTURE_FILTER_CONTROL_EXT && pname == GL_TEXTURE_LOD_BIAS_EXT)
		unit.lod_bias = value;
	else if (target == GL_TEXTURE_ENV && combine_param(pname))
		;	// As Apple's 1.2.4: taken without an error, and GL_COMBINE_EXT (which it does not name among its extensions) is not drawn by them
	else
		set_error(c, GL_INVALID_ENUM);
}

static uint32 on_TexEnv(Context *c, int f, const Arg *a)
{
	if (f == F_glTexEnvf)
		tex_env(c, a[0].u, a[1].u, (float)a[2].d, (uint32)a[2].d);
	else
		tex_env(c, a[0].u, a[1].u, (float)(int32)a[2].u, a[2].u);
	return 0;
}

static uint32 on_TexEnvv(Context *c, int f, const Arg *a)
{
	const bool colour = a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_COLOR;
	if (a[2].u == 0 || !readable(a[2].u, colour ? 16 : 4))
		return 0;
	const uint8 *p = host_addr(a[2].u);
	if (colour) {
		TexUnit &unit = c->a.tu[c->active_unit];
		for (int i = 0; i < 4; i++)
			unit.env_color[i] = clamp01(f == F_glTexEnvfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0));
	} else if (f == F_glTexEnvfv)
		tex_env(c, a[0].u, a[1].u, bef(p), (uint32)bef(p));
	else
		tex_env(c, a[0].u, a[1].u, (float)(int32)be32(p), be32(p));
	return 0;
}

static uint32 on_GetTexEnvv(Context *c, int f, const Arg *a)
{
	const TexUnit &unit = c->a.tu[c->active_unit];
	const bool is_float = f == F_glGetTexEnvfv;
	float v[4];
	int n = 1;
	bool colour = false;
	if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_MODE)
		v[0] = (float)unit.env_mode;
	else if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_COLOR) {
		memcpy(v, unit.env_color, sizeof(v));
		n = 4;
		colour = true;
	} else if (a[0].u == GL_TEXTURE_FILTER_CONTROL_EXT && a[1].u == GL_TEXTURE_LOD_BIAS_EXT)
		v[0] = unit.lod_bias;
	else {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (a[2].u == 0 || !readable(a[2].u, 4 * n))
		return 0;
	for (int i = 0; i < n; i++) {
		if (is_float)
			write_float(a[2].u + 4 * i, v[i]);
		else
			WriteMacInt32(a[2].u + 4 * i, colour ? (int32)(v[i] * 2147483647.0) : (int32)v[i]);
	}
	return 0;
}

static uint32 on_ActiveTextureARB(Context *c, int, const Arg *a)
{
	if (a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available())
		c->active_unit = a[0].u - GL_TEXTURE0_ARB;
	else
		set_error(c, GL_INVALID_ENUM);
	return 0;
}

static uint32 on_ClientActiveTextureARB(Context *c, int, const Arg *a)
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

}	// namespace gl
