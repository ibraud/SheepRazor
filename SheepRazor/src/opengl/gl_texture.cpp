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
 *  texture's base format. A 1D texture is one a single pixel high. One of
 *  the files here that call the GPU. What is an error, and what a level
 *  says of itself, is Apple's OpenGL 1.2.4 as measured:
 *  tests/opengl/apple-tex.txt.
 */

#include "gl_tex12.h"
#include "gl_guest.h"
#include "gl_log.h"
#include "gl_pixel_names.h"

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

// The 1D texture of a name; name 0 is a texture of its own, apart from the 2D one
Texture *find_texture_1d(Context *c, uint32 name)
{
	return name ? find_texture(c, name) : &c->shared->default_1d;
}

// The texture GL_TEXTURE_1D, GL_TEXTURE_2D or GL_TEXTURE_3D names on the active unit; NULL for another target
Texture *texture_of(Context *c, uint32 target)
{
	if (target == GL_TEXTURE_2D)
		return &bound_texture(c);
	if (target == GL_TEXTURE_1D) {
		const uint32 name = c->a.tu[c->active_unit].bound_1d;
		return name ? &c->shared->textures[name] : &c->shared->default_1d;
	}
	if (target == GL_TEXTURE_3D) {
		const uint32 name = c->a.tu[c->active_unit].bound_3d;
		return name ? &c->shared->textures[name] : &c->shared->default_3d;
	}
	return NULL;
}

// The three targets that have a texture
static bool texture_target(uint32 target)
{
	return target == GL_TEXTURE_1D || target == GL_TEXTURE_2D || target == GL_TEXTURE_3D;
}

// For the other files: GL_TEXTURE_1D's or GL_TEXTURE_3D's texture, or else GL_TEXTURE_2D's
Texture &target_texture(Context *c, uint32 target)
{
	return *texture_of(c, target == GL_TEXTURE_1D || target == GL_TEXTURE_3D ? target : GL_TEXTURE_2D);
}

static uint32 base_format(uint32 internal);
uint32 texture_base_format(uint32 internal)
{
	return base_format(internal);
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
	return compressed_base_format(internal);		// Or 0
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
// False for a format or type that the quick path below does not read.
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

// A colour as 0xAARRGGBB with what a texture's base format keeps of it
static inline uint32 base_pixel(float r, float g, float b, float a, uint32 base)
{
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

// What Apple's makes of an image of one component in a texture that keeps
// luminance or intensity, where OpenGL takes the red there is of it: green
// or blue is the luminance as red is, alpha is a luminance of 1 where only
// luminance is kept, and alpha is the intensity
static inline void one_component(float &r, float g, float b, float a, uint32 format, uint32 base)
{
	if (base != GL_LUMINANCE && base != GL_LUMINANCE_ALPHA && base != GL_INTENSITY)
		return;
	if (format == GL_GREEN)
		r = g;
	else if (format == GL_BLUE)
		r = b;
	else if (format == GL_ALPHA && base == GL_LUMINANCE)
		r = 1;
	else if (format == GL_ALPHA && base == GL_INTENSITY)
		r = a;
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
	one_component(r, g, b, a, format, base);
	return base_pixel(r, g, b, a, base);
}

// Colours as floats into 0xAARRGGBB in a texture's base format; 'format'
// is what the image was given as. Floats are cut off to 8 bits as
// gl_image.h's to8() does.
static void base_pixels(const std::vector<float> &rgba, size_t pixels, uint32 format, uint32 base, std::vector<uint32> &out)
{
	out.resize(pixels);
	for (size_t i = 0; i < pixels; i++) {
		const float *p = &rgba[i * 4];
		float c[4] = {p[0], p[1], p[2], p[3]};
		one_component(c[0], c[1], c[2], c[3], format, base);
		switch (base) {
		case GL_RGB: c[3] = 1; break;
		case GL_LUMINANCE: c[1] = c[2] = c[0]; c[3] = 1; break;
		case GL_LUMINANCE_ALPHA: c[1] = c[2] = c[0]; break;
		case GL_ALPHA: c[0] = c[1] = c[2] = 1; break;
		case GL_INTENSITY: c[1] = c[2] = c[3] = c[0]; break;
		}
		out[i] = gl_image::argb(c);
	}
}

// The guest's image as 0xAARRGGBB in the texture's base format. The caller
// has checked the format and type. False if the memory is not the guest's.
bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	ImageRows rows;
	if (type != GL_UNSIGNED_BYTE || !c->a.transfer.plain() || !image_rows(c->ca, w, format, type, rows)) {
		// Every other format and type, and the pixel transfer: by way of floats
		if (!image_colors(c, addr, w, h, format, type, c->colors, true))
			return false;
		base_pixels(c->colors, (size_t)w * h, format, base, out);
		return true;
	}
	// Unsigned bytes, which is what programs give
	const int n = rows.components, size = rows.size, group = rows.group;
	const uint32 row_bytes = rows.row_bytes;
	const uint32 start = addr + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * group;
	if (!readable(start, (h - 1) * row_bytes + w * group))
		return false;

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

static bool power_of_two(int n)
{
	return n > 0 && (n & (n - 1)) == 0;
}

// What a new level of a texture may be, for glTexImage and glCopyTexImage
// of either number of dimensions (h is 1 for one). GL_NO_ERROR if it may.
// 'big' says that only its size is against it, which a proxy answers
// without an error. Apple's gives GL_INVALID_ENUM for an internal format or
// a border that is not one, where OpenGL 1.1 says GL_INVALID_VALUE.
static uint32 level_error(int dims, int level, uint32 internal, int w, int h, int border, bool &big)
{
	big = false;
	if (base_format(internal) == 0 || (border != 0 && border != 1))
		return GL_INVALID_ENUM;
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0)
		return GL_INVALID_VALUE;
	if (w == 0 || h == 0)
		return GL_NO_ERROR;			// Nothing happens, and it is no error
	const int iw = w - 2 * border, ih = dims == 2 ? h - 2 * border : 1;
	if (iw > MAX_TEXTURE_SIZE || ih > MAX_TEXTURE_SIZE) {
		big = true;
		return GL_INVALID_VALUE;
	}
	if (!power_of_two(iw) || !power_of_two(ih))
		return GL_INVALID_VALUE;
	return GL_NO_ERROR;
}

// Gives a texture's level an image of w by h pixels, border included (h is
// 1 for a 1D texture, whose border is at its two ends only). The image is
// 0xAARRGGBB in the base format of 'internal', or NULL for none given.
// The GPU gets the part inside the border; the whole of a bordered image
// is kept here, for glGetTexImage.
static void set_level(Context *c, Texture &t, int dims, int level, uint32 internal, int w, int h, int border, const uint32 *image)
{
	const int iw = w - 2 * border, ih = dims == 2 ? h - 2 * border : 1;
	const int y0 = dims == 2 ? border : 0;
	forget_compressed(t, level);
	t.level_w[level] = (uint16)w;
	t.level_h[level] = (uint16)h;
	t.level_internal[level] = internal;
	t.level_border[level] = (uint8)border;
	if (border && image)
		t.bordered[level].assign(image, image + (size_t)w * h);
	else if (border)
		t.bordered[level].assign((size_t)w * h, 0);
	else
		std::vector<uint32>().swap(t.bordered[level]);

	const int w0 = iw << level, h0 = ih << level;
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
		if (level == 0)
			t.internal = internal;
	} else if (level >= t.levels || level_size(t.w, level) != iw || level_size(t.h, level) != ih) {
		// A level that is not of this texture's pyramid: kept for what it says of itself, and never drawn
		Note("level %d is %dx%d, not of a %dx%d texture", level, iw, ih, t.w, t.h);
		t.defined &= ~(1u << level);
		return;
	}
	if (!t.gpu)
		return;
	t.defined |= 1u << level;
	tex_base_level_changed(t);
	if (!image) {
		std::vector<uint32> zero((size_t)iw * ih, 0);
		gpu::TextureUpdateRect(t.gpu, level, 0, 0, iw, ih, &zero[0]);
	} else if (!border)
		gpu::TextureUpdateRect(t.gpu, level, 0, 0, iw, ih, image);
	else {
		std::vector<uint32> inner((size_t)iw * ih);
		for (int y = 0; y < ih; y++)
			memcpy(&inner[(size_t)y * iw], image + (size_t)(y + y0) * w + border, (size_t)iw * 4);
		gpu::TextureUpdateRect(t.gpu, level, 0, 0, iw, ih, &inner[0]);
	}
}

// Writes w by h pixels at (x, y) of a level, counted from inside its border
static void set_rect(Texture &t, int dims, int level, int x, int y, int w, int h, const uint32 *image)
{
	const int border = t.level_border[level];
	if (border) {
		// Into the kept image, and what is inside the border on to the GPU
		const int lw = t.level_w[level], lh = t.level_h[level], yb = dims == 2 ? border : 0;
		std::vector<uint32> &kept = t.bordered[level];
		for (int j = 0; j < h; j++)
			for (int i = 0; i < w; i++) {
				const int kx = x + border + i, ky = y + yb + j;
				if (kx >= 0 && kx < lw && ky >= 0 && ky < lh)
					kept[(size_t)ky * lw + kx] = image[(size_t)j * w + i];
			}
	}
	if (!t.gpu || !(t.defined & (1u << level)))
		return;
	const int iw = level_size(t.w, level), ih = level_size(t.h, level);
	const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
	const int x1 = x + w > iw ? iw : x + w, y1 = y + h > ih ? ih : y + h;
	if (x1 <= x0 || y1 <= y0)
		return;
	if (x0 == x && y0 == y && x1 == x + w && y1 == y + h) {
		gpu::TextureUpdateRect(t.gpu, level, x, y, w, h, image);
		return;
	}
	std::vector<uint32> part((size_t)(x1 - x0) * (y1 - y0));
	for (int j = y0; j < y1; j++)
		memcpy(&part[(size_t)(j - y0) * (x1 - x0)], image + (size_t)(j - y) * w + (x0 - x), (size_t)(x1 - x0) * 4);
	gpu::TextureUpdateRect(t.gpu, level, x0, y0, x1 - x0, y1 - y0, &part[0]);
}

// A 1D or 2D texture's base format is its base level's (OpenGL 1.2.1,
// 3.8.3): called when that level gets an image, and when another becomes
// the base level. A 3D texture's is set where its GPU texture is made.
void tex_base_level_changed(Texture &t)
{
	const int32 b = t.base_level;
	if (t.target != GL_TEXTURE_3D && b >= 0 && b < MAX_LEVELS && t.level_w[b])
		t.base = base_format(t.level_internal[b]);
}

void tex_level_argb(Context *c, Texture &t, int level, uint32 internal, int w, int h, int border, const uint32 *image)
{
	set_level(c, t, 2, level, internal, w, h, border, image);
}

void tex_rect_argb(Texture &t, int level, int x, int y, int w, int h, const uint32 *image)
{
	set_rect(t, 2, level, x, y, w, h, image);
}

// The error of an image's format and type for a texture, or GL_NO_ERROR.
// Depths and stencil values are no texture.
uint32 tex_format_error(uint32 format, uint32 type)
{
	if (const uint32 e = image_error(format, type))
		return e;
	// Apple's says this of a bitmap of colour indices, and so do we
	if (type == px::BITMAP)
		return format == GL_COLOR_INDEX ? GL_OUT_OF_MEMORY : GL_INVALID_ENUM;
	if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT)
		return GL_INVALID_OPERATION;
	return GL_NO_ERROR;
}

// glTexImage1D and glTexImage2D (h is 1 and dims 1 for the first)
static void tex_image(Context *c, int dims, uint32 target, int level, uint32 internal, int w, int h, int border,
	uint32 format, uint32 type, uint32 pixels)
{
	const uint32 real = dims == 2 ? GL_TEXTURE_2D : GL_TEXTURE_1D;
	const uint32 proxy = dims == 2 ? GL_PROXY_TEXTURE_2D : GL_PROXY_TEXTURE_1D;
	if (target != real && target != proxy) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	bool big;
	uint32 e = level_error(dims, level, internal, w, h, border, big);
	if (target == proxy && big) {
		// Too big is what a proxy is asked about: it answers with zeros, and it is no error
		c->proxy[dims - 1][level] = ProxyLevel();
		return;
	}
	bool bitmap_level = false;
	if (!e) {
		e = tex_format_error(format, type);
		bitmap_level = e == GL_OUT_OF_MEMORY;
	}
	// Apple's makes no texture of an image whose bytes are to be swapped, and says this
	if (!e && c->ca.unpack_swap && target != proxy)
		e = GL_OUT_OF_MEMORY;
	if (e) {
		// A bitmap of colour indices: Apple's keeps the level's size and
		// then has no memory for the image
		if (bitmap_level && target != proxy && w != 0 && h != 0)
			set_level(c, *texture_of(c, target), dims, level, internal, w, h, border, NULL);
		set_error(c, e);
		return;
	}
	if (w == 0 || h == 0)
		return;
	// A compressed internal format: its base format, or the image is compressed (gl_compressed.cpp)
	internal = stored_internal_format(internal, dims, border);
	if (target == proxy) {
		ProxyLevel &p = c->proxy[dims - 1][level];
		p = ProxyLevel();
		p.w = w;
		p.h = h;
		p.border = border;
		p.internal = internal;
		if (compressed_format(internal)) {
			p.compressed = 1;
			p.csize = compressed_size(internal, w, h);
		}
		return;
	}

	Texture &t = *texture_of(c, target);
	std::vector<uint32> &image = c->pixels;
	const bool given = pixels != 0 && unpack_image(c, pixels, w, h, format, type, base_format(internal), image);
	std::vector<uint8> bytes;
	if (compressed_format(internal))
		compress_image(internal, w, h, given ? &image[0] : NULL, bytes);
	set_level(c, t, dims, level, internal, w, h, border, given ? &image[0] : NULL);
	if (compressed_format(internal))
		keep_compressed(t, level, bytes);
}

// glTexSubImage1D and glTexSubImage2D
static void tex_sub_image(Context *c, int dims, uint32 target, int level, int x, int y, int w, int h,
	uint32 format, uint32 type, uint32 pixels)
{
	if (target != (dims == 2 ? GL_TEXTURE_2D : GL_TEXTURE_1D)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	Texture &t = *texture_of(c, target);
	if (t.level_w[level] == 0) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	// Apple's takes no colour indices here, and says GL_INVALID_OPERATION of any format it does not take
	if (!gl_image::components(format) || !gl_image::is_color(format)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (const uint32 e = image_error(format, type)) {
		set_error(c, e);
		return;
	}
	const int b = t.level_border[level], yb = dims == 2 ? b : 0;
	const int lw = t.level_w[level] - 2 * b, lh = t.level_h[level] - 2 * yb;
	// Apple's lets the far edge go a border's width too far; set_rect() writes what is inside
	if (x < -b || y < -yb || w < 0 || h < 0 || x + w > lw + 2 * b || y + h > lh + 2 * yb) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (t.level_compressed[level])
		if (const uint32 e = compressed_rect_error(t, level, x, y, w, h)) {
			set_error(c, e);
			return;
		}
	if (w == 0 || h == 0 || pixels == 0)
		return;
	if (unpack_image(c, pixels, w, h, format, type, base_format(t.level_internal[level]), c->pixels)) {
		if (t.level_compressed[level])
			recompress_rect(t, level, x, y, w, h, &c->pixels[0]);
		set_rect(t, dims, level, x, y, w, h, &c->pixels[0]);
	}
}

// The pixels read into c->colors, through the pixel transfer, as a
// texture's. The luminance of a copy is the sum of red, green and blue in
// Apple's, as glReadPixels makes it (OpenGL says the red).
void copied_pixels(Context *c, size_t pixels, uint32 base, std::vector<uint32> &image)
{
	std::vector<float> &rgba = c->colors;
	gl_image::transfer_colors(c->a.transfer, c->maps, &rgba[0], pixels);
	if (base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA)
		for (size_t i = 0; i < pixels; i++)
			rgba[i * 4] = clamp01(rgba[i * 4] + rgba[i * 4 + 1] + rgba[i * 4 + 2]);
	base_pixels(rgba, pixels, GL_RGBA, base, image);
}

// glCopyTexImage1D and glCopyTexImage2D: the read buffer's pixels, through
// the pixel transfer, as a level's image
static void copy_tex_image(Context *c, int dims, uint32 target, int level, uint32 internal, int x, int y, int w, int h, int border)
{
	if (target == (dims == 2 ? GL_PROXY_TEXTURE_2D : GL_PROXY_TEXTURE_1D))
		return;			// Nothing, and no error, as Apple's
	if (target != (dims == 2 ? GL_TEXTURE_2D : GL_TEXTURE_1D)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	bool big;
	// Apple's takes the numbers 1 to 4 here too, which OpenGL does not, and
	// says GL_INVALID_ENUM of plain GL_INTENSITY (and leaves a texture of
	// odd pixels; here the texture stays as it was)
	uint32 e = level_error(dims, level, internal, w, h, border, big);
	if (!e && internal == GL_INTENSITY)
		e = GL_INVALID_ENUM;
	if (e) {
		set_error(c, e);
		return;
	}
	if (w == 0 || h == 0)
		return;
	std::vector<uint8> inside;
	if (!read_colors(c, x, y, w, h, c->colors, inside))
		return;
	internal = stored_internal_format(internal, dims, border);
	std::vector<uint32> image;
	copied_pixels(c, (size_t)w * h, base_format(internal), image);
	std::vector<uint8> bytes;
	if (compressed_format(internal))
		compress_image(internal, w, h, &image[0], bytes);
	Texture &t = *texture_of(c, target);
	set_level(c, t, dims, level, internal, w, h, border, &image[0]);
	if (compressed_format(internal))
		keep_compressed(t, level, bytes);
}

static void copy_tex_sub_image(Context *c, int dims, uint32 target, int level, int xoff, int yoff, int x, int y, int w, int h)
{
	if (target != (dims == 2 ? GL_TEXTURE_2D : GL_TEXTURE_1D)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	Texture &t = *texture_of(c, target);
	if (t.level_w[level] == 0) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	const int b = t.level_border[level], yb = dims == 2 ? b : 0;
	const int lw = t.level_w[level] - 2 * b, lh = t.level_h[level] - 2 * yb;
	if (xoff < -b || yoff < -yb || w < 0 || h < 0 || xoff + w > lw + b || yoff + h > lh + yb) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (t.level_compressed[level])
		if (const uint32 e = compressed_rect_error(t, level, xoff, yoff, w, h)) {
			set_error(c, e);
			return;
		}
	if (w == 0 || h == 0)
		return;
	std::vector<uint8> inside;
	if (!read_colors(c, x, y, w, h, c->colors, inside))
		return;
	std::vector<uint32> image;
	copied_pixels(c, (size_t)w * h, base_format(t.level_internal[level]), image);
	if (t.level_compressed[level])
		recompress_rect(t, level, xoff, yoff, w, h, &image[0]);
	set_rect(t, dims, level, xoff, yoff, w, h, &image[0]);
}

// The pixels of a level that has no border, as the GPU has them: the
// texture drawn at the level's size into a target of its own, and that read
// back. The first row is the image's first.
static bool level_pixels(const Texture &t, int level, std::vector<uint32> &out)
{
	if (!t.gpu || !(t.defined & (1u << level)))
		return false;
	const int w = level_size(t.w, level), h = level_size(t.h, level);
	void *target = gpu::TargetNew(w, h);
	if (!target)
		return false;
	gpu::State s;
	s.src_factor = gpu::BF_ONE;
	s.dst_factor = gpu::BF_ZERO;
	s.texture = t.gpu;
	s.sample = gpu::SAMPLE_GIVEN | gpu::SAMPLE_MIP_NEAREST;		// Nearest, of the level this size picks
	s.max_level = (uint8)level;
	const float xs[4] = {0, (float)w, (float)w, 0}, ys[4] = {0, 0, (float)h, (float)h};
	gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i];
		q[i].y = ys[i];
		q[i].inv_w = 1;
		q[i].r = q[i].g = q[i].b = q[i].a = 1;
		q[i].u = xs[i] / w;
		q[i].v = ys[i] / h;
		q[i].kr = q[i].kg = q[i].kb = 1;
	}
	const gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	gpu::Draw(target, s, tri, 6);
	out.resize((size_t)w * h);
	const bool ok = gpu::Finish(target, &out[0]);
	gpu::TargetDelete(target);
	return ok;
}

// glGetTexImage: a level's image, border included, through the pixel
// transfer into the guest's memory. A luminance texture gives its
// luminance as red, green and blue, an alpha texture gives black, and
// luminance comes out as the red there is (not the sum glReadPixels makes).
static void get_tex_image(Context *c, const Arg *a)
{
	const uint32 target = a[0].u, format = a[2].u, type = a[3].u, pixels = a[4].u;
	const int level = (int32)a[1].u;
	if (target == GL_TEXTURE_3D) {
		get_tex_image_3d(c, a);
		return;
	}
	if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (gl_image::type_bytes(type) == 0 || type == GL_DOUBLE) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (!gl_image::components(format) || !gl_image::is_color(format)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (const uint32 e = image_error(format, type)) {
		set_error(c, e);
		return;
	}
	const Texture &t = *texture_of(c, target);
	const int w = t.level_w[level], h = t.level_h[level];
	if (w == 0 || pixels == 0)
		return;
	std::vector<uint32> got;
	const std::vector<uint32> *image = &t.bordered[level];
	if (!t.level_border[level]) {
		if (!level_pixels(t, level, got))
			return;
		image = &got;
	}
	const uint32 base = base_format(t.level_internal[level]);
	std::vector<float> &rgba = c->colors;
	rgba.resize((size_t)w * h * 4);
	const bool lum_out = format == GL_LUMINANCE || format == GL_LUMINANCE_ALPHA;
	const bool lum_base = base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA || base == GL_INTENSITY || base == GL_ALPHA;
	for (size_t i = 0; i < (size_t)w * h; i++) {
		float *p = &rgba[i * 4];
		gl_image::from_argb((*image)[i], p);
		if (base == GL_ALPHA)
			p[0] = p[1] = p[2] = 0;
		// The luminance of a texture that keeps one is that; of colours, their sum
		if (lum_out && lum_base)
			p[1] = p[2] = 0;
		// Apple's finds no green or blue in luminance with alpha (it does in luminance alone)
		if (base == GL_LUMINANCE_ALPHA && (format == GL_GREEN || format == GL_BLUE))
			p[1] = p[2] = 0;
	}
	store_colors(c, &rgba[0], NULL, w, h, format, type, pixels);
}

static void tex_parameter(Context *c, uint32 target, uint32 pname, float value)
{
	if (!texture_target(target)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = *texture_of(c, target);
	const uint32 v = (uint32)value;
	// The values are those Apple's renderer takes: gl_check.cpp, check_TexParameter
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER: t.min_filter = v; break;
	case GL_TEXTURE_MAG_FILTER: t.mag_filter = v; break;
	case GL_TEXTURE_WRAP_S: t.wrap_s = v; break;
	case GL_TEXTURE_WRAP_T: t.wrap_t = v; break;
	case GL_TEXTURE_WRAP_R: t.wrap_r = v; break;
	// OpenGL 1.2's levels (3.8.3): a 3D texture's GPU texture is made from them
	case GL_TEXTURE_BASE_LEVEL: t.base_level = (int32)value; t.stale = true; tex_base_level_changed(t); break;
	case GL_TEXTURE_MAX_LEVEL: t.max_level = (int32)value; t.stale = true; break;
	case GL_TEXTURE_MIN_LOD: t.min_lod = value; break;
	case GL_TEXTURE_MAX_LOD: t.max_lod = value; break;
	case GL_TEXTURE_PRIORITY: t.priority = clamp01(value); break;
	case GL_TEXTURE_MAX_ANISOTROPY_EXT: t.max_anisotropy = value; break;		// Kept
	case GL_TEXTURE_BORDER_COLOR: break;		// Takes four values: see on_TexParameterv
	default: set_error(c, GL_INVALID_ENUM); break;
	}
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
		for (int u = 0; u < MAX_UNITS; u++) {
			if ((*k)->a.tu[u].bound_2d == name)
				(*k)->a.tu[u].bound_2d = 0;
			if ((*k)->a.tu[u].bound_1d == name)
				(*k)->a.tu[u].bound_1d = 0;
			if ((*k)->a.tu[u].bound_3d == name)
				(*k)->a.tu[u].bound_3d = 0;
		}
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
	const uint32 target = a[0].u, name = a[1].u;
	if (!texture_target(target)) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (name != 0 || target == GL_TEXTURE_2D) {
		// Made at its first binding, and of that target from then on
		Texture &t = c->shared->textures[name];
		if (name != 0 && t.target != 0 && t.target != target) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		t.target = target;
	}
	TexUnit &unit = c->a.tu[c->active_unit];
	(target == GL_TEXTURE_2D ? unit.bound_2d : target == GL_TEXTURE_3D ? unit.bound_3d : unit.bound_1d) = name;
	return 0;
}

static uint32 on_IsTexture(Context *c, int, const Arg *a)
{
	return a[0].u && find_texture(c, a[0].u) ? GL_TRUE : GL_FALSE;
}

static uint32 on_AreTexturesResident(Context *c, int, const Arg *a)
{
	const int n = (int32)a[0].u;
	// As Apple's software renderer answered: a name that is no texture, or
	// zero, is an error and nothing is written; a texture is resident while
	// it is bound, and the answer is true when all of them are
	if (n <= 0 || a[1].u == 0 || !readable(a[1].u, 4 * n))
		return GL_FALSE;
	const uint8 *names = host_addr(a[1].u);
	for (int i = 0; i < n; i++)
		if (be32(names + 4 * i) == 0 || !find_texture(c, be32(names + 4 * i))) {
			set_error(c, GL_INVALID_VALUE);
			return GL_FALSE;
		}
	bool all = true;
	for (int i = 0; i < n; i++) {
		const uint32 name = be32(names + 4 * i);
		bool bound = false;
		for (int u = 0; u < MAX_UNITS; u++)
			bound = bound || c->a.tu[u].bound_2d == name || c->a.tu[u].bound_1d == name || c->a.tu[u].bound_3d == name;
		all = all && bound;
		if (a[2].u && readable(a[2].u + i, 1))
			WriteMacInt8(a[2].u + i, bound);
	}
	return all ? GL_TRUE : GL_FALSE;
}

static inline int I(const Arg &a)
{
	return (int32)a.u;
}

static uint32 on_TexImage2D(Context *c, int, const Arg *a)
{
	tex_image(c, 2, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), I(a[5]), a[6].u, a[7].u, a[8].u);
	return 0;
}

static uint32 on_TexImage1D(Context *c, int, const Arg *a)
{
	tex_image(c, 1, a[0].u, I(a[1]), a[2].u, I(a[3]), 1, I(a[4]), a[5].u, a[6].u, a[7].u);
	return 0;
}

static uint32 on_TexSubImage2D(Context *c, int, const Arg *a)
{
	tex_sub_image(c, 2, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[4]), I(a[5]), a[6].u, a[7].u, a[8].u);
	return 0;
}

static uint32 on_TexSubImage1D(Context *c, int, const Arg *a)
{
	tex_sub_image(c, 1, a[0].u, I(a[1]), I(a[2]), 0, I(a[3]), 1, a[4].u, a[5].u, a[6].u);
	return 0;
}

static uint32 on_CopyTexImage2D(Context *c, int, const Arg *a)
{
	copy_tex_image(c, 2, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), I(a[5]), I(a[6]), I(a[7]));
	return 0;
}

static uint32 on_CopyTexImage1D(Context *c, int, const Arg *a)
{
	copy_tex_image(c, 1, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), I(a[5]), 1, I(a[6]));
	return 0;
}

static uint32 on_CopyTexSubImage2D(Context *c, int, const Arg *a)
{
	copy_tex_sub_image(c, 2, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[4]), I(a[5]), I(a[6]), I(a[7]));
	return 0;
}

static uint32 on_CopyTexSubImage1D(Context *c, int, const Arg *a)
{
	copy_tex_sub_image(c, 1, a[0].u, I(a[1]), I(a[2]), 0, I(a[3]), I(a[4]), I(a[5]), 1);
	return 0;
}

static uint32 on_GetTexImage(Context *c, int, const Arg *a)
{
	get_tex_image(c, a);
	return 0;
}

static uint32 on_TexParameter(Context *c, int f, const Arg *a)
{
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterf ? (float)a[2].d : (float)(int32)a[2].u);
	return 0;
}

static uint32 on_TexParameterv(Context *c, int f, const Arg *a)
{
	if (a[1].u == GL_TEXTURE_BORDER_COLOR) {
		// Kept for glGetTexParameter; nothing is drawn with it
		if (texture_target(a[0].u) && a[2].u && readable(a[2].u, 16)) {
			Texture &t = *texture_of(c, a[0].u);
			const uint8 *p = host_addr(a[2].u);
			for (int i = 0; i < 4; i++)
				t.border_color[i] = clamp01(f == F_glTexParameterfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0));
		}
		return 0;
	}
	if (a[2].u == 0 || !readable(a[2].u, 4))
		return 0;
	tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterfv ? bef(host_addr(a[2].u)) : (float)(int32)ReadMacInt32(a[2].u));
	return 0;
}

static uint32 on_TexEnv(Context *c, int f, const Arg *a)
{
	if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_MODE)
		c->a.tu[c->active_unit].env_mode = f == F_glTexEnvf ? (uint32)a[2].d : a[2].u;
	else if (a[0].u == GL_TEXTURE_FILTER_CONTROL_EXT)		// Kept
		c->a.tu[c->active_unit].lod_bias = f == F_glTexEnvf ? (float)a[2].d : (float)(int32)a[2].u;
	return 0;
}

static uint32 on_TexEnvv(Context *c, int f, const Arg *a)
{
	if (a[2].u == 0 || !readable(a[2].u, a[1].u == GL_TEXTURE_ENV_COLOR ? 16 : 4))
		return 0;
	const uint8 *p = host_addr(a[2].u);
	TexUnit &unit = c->a.tu[c->active_unit];
	if (a[0].u == GL_TEXTURE_FILTER_CONTROL_EXT) {
		unit.lod_bias = f == F_glTexEnvfv ? bef(p) : (float)(int32)be32(p);
		return 0;
	}
	if (a[0].u != GL_TEXTURE_ENV)
		return 0;
	if (a[1].u == GL_TEXTURE_ENV_MODE)
		unit.env_mode = f == F_glTexEnvfv ? (uint32)bef(p) : be32(p);
	else if (a[1].u == GL_TEXTURE_ENV_COLOR)
		for (int i = 0; i < 4; i++)
			unit.env_color[i] = clamp01(f == F_glTexEnvfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0));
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
	{F_glTexImage1D, on_TexImage1D},
	{F_glTexSubImage1D, on_TexSubImage1D},
	{F_glCopyTexImage1D, on_CopyTexImage1D},
	{F_glCopyTexImage2D, on_CopyTexImage2D},
	{F_glCopyTexSubImage1D, on_CopyTexSubImage1D},
	{F_glCopyTexSubImage2D, on_CopyTexSubImage2D},
	{F_glGetTexImage, on_GetTexImage},
	{F_glTexParameterf, on_TexParameter},
	{F_glTexParameteri, on_TexParameter},
	{F_glTexParameterfv, on_TexParameterv},
	{F_glTexParameteriv, on_TexParameterv},
	{F_glTexEnvf, on_TexEnv},
	{F_glTexEnvi, on_TexEnv},
	{F_glTexEnvfv, on_TexEnvv},
	{F_glTexEnviv, on_TexEnvv},
	{F_glActiveTextureARB, on_ActiveTextureARB},
	{F_glClientActiveTextureARB, on_ClientActiveTextureARB},
	{-1, NULL}
};

}	// namespace gl
