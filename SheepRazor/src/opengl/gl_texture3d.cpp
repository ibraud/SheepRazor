/*
 *  gl_texture3d.cpp - OpenGL for the guest: 3D textures
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver. GNU General Public License, version 2 or later.
 *
 *  OpenGL 1.2's 3D textures (and EXT_texture3D, which is the same under
 *  other names): glTexImage3D, glTexSubImage3D, glCopyTexSubImage3D,
 *  GL_TEXTURE_3D and its proxy, and the pixel storage of 3D images
 *  (GL_x_IMAGE_HEIGHT, GL_x_SKIP_IMAGES). Apple's OpenGL 1.2.4 exports the
 *  three calls and does nothing in them; here they are done as the
 *  OpenGL 1.2.1 specification has them (3.8.1, 3.8.2 and 3.8.10).
 *
 *  A 3D texture keeps every level's image here, border included, as
 *  0xAARRGGBB in its base format. Its GPU texture is made from them when it
 *  is first drawn after a level was given anew or GL_TEXTURE_BASE_LEVEL or
 *  GL_TEXTURE_MAX_LEVEL changed: the GPU's level 0 is the base level, and
 *  it has the levels after it that follow on (each half the one before, of
 *  the same internal format and border). Changes to part of a level go to
 *  the GPU texture at once.
 */

#include "gl_tex12.h"
#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

Texture *find_texture_3d(Context *c, uint32 name)
{
	return name ? find_texture(c, name) : &c->shared->default_3d;
}

static bool power_of_two(int n)
{
	return n > 0 && (n & (n - 1)) == 0;
}

// The greatest level a 3D texture has: its largest is MAX_3D_TEXTURE_SIZE
static int max_level_3d()
{
	int n = 0;
	while ((1 << n) < MAX_3D_TEXTURE_SIZE)
		n++;
	return n;
}

// OpenGL 1.2.1, 3.8.1: a level, a border and sizes that cannot be are
// GL_INVALID_VALUE, and so is an internal format that is not one
uint32 level_error_3d(int level, uint32 internal, int w, int h, int d, int border, bool &big)
{
	big = false;
	if (texture_base_format(internal) == 0 || (border != 0 && border != 1))
		return GL_INVALID_VALUE;
	if (level < 0 || level > max_level_3d() || w < 0 || h < 0 || d < 0)
		return GL_INVALID_VALUE;
	const int iw = w - 2 * border, ih = h - 2 * border, id = d - 2 * border;
	if (iw > MAX_3D_TEXTURE_SIZE || ih > MAX_3D_TEXTURE_SIZE || id > MAX_3D_TEXTURE_SIZE) {
		big = true;
		return GL_INVALID_VALUE;
	}
	if (!power_of_two(iw) || !power_of_two(ih) || !power_of_two(id))
		return GL_INVALID_VALUE;
	return GL_NO_ERROR;
}

// Gives a level its image of w by h by d texels, border included (NULL: zeros)
static void set_level_3d(Texture &t, int level, uint32 internal, int w, int h, int d, int border, const uint32 *image)
{
	const size_t n = (size_t)w * h * d;
	t.level_w[level] = (uint16)w;
	t.level_h[level] = (uint16)h;
	t.level_d[level] = (uint16)d;
	t.level_internal[level] = internal;
	t.level_border[level] = (uint8)border;
	forget_compressed(t, level);
	if (image)
		t.bordered[level].assign(image, image + n);
	else
		t.bordered[level].assign(n, 0);
	if (level == 0)
		t.internal = internal;
	t.stale = true;
	t.atlas_stale = true;
}

// The part of a level inside its border, as the GPU takes it: a box of
// w by h by d texels from (x, y, z) inside the border
static void upload_box(Texture &t, int level, int x, int y, int z, int w, int h, int d)
{
	const int b = t.level_border[level];
	const int lw = t.level_w[level], lh = t.level_h[level];
	const std::vector<uint32> &kept = t.bordered[level];
	std::vector<uint32> box((size_t)w * h * d);
	for (int k = 0; k < d; k++)
		for (int j = 0; j < h; j++)
			memcpy(&box[((size_t)k * h + j) * w], &kept[((size_t)(z + b + k) * lh + (y + b + j)) * lw + x + b], (size_t)w * 4);
	gpu::TextureUpdateBox(t.gpu, level - t.gpu_base, x, y, z, w, h, d, &box[0]);
}

static int half(int n)
{
	return n > 1 ? n / 2 : 1;
}

// How many levels a complete pyramid has from a base level of this size
static int pyramid_levels(int w, int h, int d)
{
	int n = 1;
	while (w > 1 || h > 1 || d > 1) {
		w = half(w); h = half(h); d = half(d);
		n++;
	}
	return n;
}

// Makes the GPU texture from the levels as they are now: the base level
// and those after it that follow on, up to GL_TEXTURE_MAX_LEVEL
static void build_volume(Texture &t)
{
	t.stale = false;
	t.atlas_stale = true;
	if (t.gpu)
		gpu::TextureDelete(t.gpu);
	t.gpu = NULL;
	t.levels = 0;
	t.defined = 0;
	const int base = t.base_level;
	if (base < 0 || base >= MAX_LEVELS || base > t.max_level || t.level_w[base] == 0)
		return;
	const int b = t.level_border[base];
	int w = t.level_w[base] - 2 * b, h = t.level_h[base] - 2 * b, d = t.level_d[base] - 2 * b;
	if (w <= 0 || h <= 0 || d <= 0)
		return;
	int n = 1;
	for (int lw = w, lh = h, ld = d; (lw > 1 || lh > 1 || ld > 1) && base + n < MAX_LEVELS && base + n <= t.max_level; n++) {
		lw = half(lw); lh = half(lh); ld = half(ld);
		const int l = base + n;
		if (t.level_w[l] != lw + 2 * b || t.level_h[l] != lh + 2 * b || t.level_d[l] != ld + 2 * b
				|| t.level_internal[l] != t.level_internal[base] || t.level_border[l] != b)
			break;
	}
	t.gpu = gpu::TextureNew3D(w, h, d, n);
	if (!t.gpu)
		return;
	t.w = w; t.h = h; t.d = d;
	t.levels = n;
	t.gpu_base = base;
	t.base = texture_base_format(t.level_internal[base]);
	t.defined = (1u << n) - 1;
	for (int i = 0; i < n; i++, w = half(w), h = half(h), d = half(d))
		upload_box(t, base + i, 0, 0, 0, w, h, d);
}

// The image the engine samples a 3D texture's border texels from
// (gpu::HAND_TEXELS, for GL_CLAMP under a linear filter): every level of
// the GPU texture as it was given, border included, side by side along x
// from the base level. NULL if the levels have no border, or it cannot be
// made. Call it after volume_ready().
void *volume_atlas(Texture &t)
{
	if (!t.gpu || t.levels <= 0)
		return NULL;
	for (int i = 0; i < t.levels; i++)
		if (t.level_border[t.gpu_base + i] != 1)
			return NULL;
	if (t.gpu_atlas && !t.atlas_stale)
		return t.gpu_atlas;
	int aw, ah, ad;
	gpu::hand_atlas_size_3d(t.w, t.h, t.d, aw, ah, ad);
	std::vector<uint32> image((size_t)aw * ah * ad, 0);
	for (int i = 0; i < t.levels; i++) {
		const int level = t.gpu_base + i;
		const int lw = t.level_w[level], lh = t.level_h[level], ld = t.level_d[level];
		const int x0 = gpu::hand_atlas_x(t.w, i);
		if (x0 + lw > aw || lh > ah || ld > ad || t.bordered[level].size() != (size_t)lw * lh * ld)
			continue;
		for (int z = 0; z < ld; z++)
			for (int y = 0; y < lh; y++)
				memcpy(&image[((size_t)z * ah + y) * aw + x0], &t.bordered[level][((size_t)z * lh + y) * lw], (size_t)lw * 4);
	}
	if (t.gpu_atlas)
		gpu::TextureDelete(t.gpu_atlas);
	t.gpu_atlas = gpu::TextureNew3D(aw, ah, ad, 1);
	if (t.gpu_atlas)
		gpu::TextureUpdateBox(t.gpu_atlas, 0, 0, 0, 0, aw, ah, ad, &image[0]);
	t.atlas_stale = false;
	return t.gpu_atlas;
}

// OpenGL 1.2.1, 3.8.10: with a filter that needs no mipmaps the base level
// is enough; with one that does, every level from the base level to the
// last (of one texel, or GL_TEXTURE_MAX_LEVEL) has to follow on
bool volume_ready(Context *, Texture &t)
{
	if (t.stale)
		build_volume(t);
	if (!t.gpu)
		return false;
	if (t.min_filter == GL_NEAREST || t.min_filter == GL_LINEAR)
		return true;
	// With a max level of 2^31 - 1 and a base level of 0 this is 2^31, past an int
	const int all = pyramid_levels(t.w, t.h, t.d);
	const long long to_max = (long long)t.max_level - t.base_level + 1;
	return t.levels == (all < to_max ? all : (int)to_max);
}

// The guest's 3D image as 0xAARRGGBB in a base format: d images of w by h,
// GL_UNPACK_IMAGE_HEIGHT rows apart (the height where that is 0), after
// GL_UNPACK_SKIP_IMAGES of them (OpenGL 1.2.1, 3.6.4 and 3.8.1)
static bool unpack_volume(Context *c, uint32 addr, int w, int h, int d, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	const gl_image::Layout l = gl_image::layout(unpack_store(c->ca), w, h, format, type);
	const uint32 rows = c->ca.unpack_image_height > 0 ? (uint32)c->ca.unpack_image_height : (uint32)h;
	const uint64 image_bytes = gl_image::extent_mul(l.row_bytes, rows);
	out.resize((size_t)w * h * d);
	std::vector<uint32> &one = c->pixels;
	for (int k = 0; k < d; k++) {
		// An image that would start at 2^32 or beyond is not the guest's
		const uint64 at = gl_image::extent_mul((uint64)(uint32)c->ca.unpack_skip_images + k, image_bytes);
		if (addr + at >= gl_image::BEYOND)
			return not_readable();
		if (!unpack_image(c, addr + (uint32)at, w, h, format, type, base, one))
			return false;
		memcpy(&out[(size_t)k * w * h], &one[0], (size_t)w * h * 4);
	}
	return true;
}

bool tex_image_3d_argb(Context *c, uint32 target, int level, uint32 internal, int w, int h, int d, int border, const uint32 *image)
{
	if (target != GL_TEXTURE_3D && target != GL_PROXY_TEXTURE_3D) {
		set_error(c, GL_INVALID_ENUM);
		return false;
	}
	bool big;
	const uint32 e = level_error_3d(level, internal, w, h, d, border, big);
	if (target == GL_PROXY_TEXTURE_3D) {
		// A proxy answers what could be made: zeros for what could not, and that is no error
		ProxyLevel &p = c->proxy[2][level < 0 || level >= MAX_LEVELS ? 0 : level];
		if (e && !big) {
			set_error(c, e);
			return false;
		}
		p = ProxyLevel();
		if (!e) {
			p.w = w; p.h = h; p.d = d;
			p.border = border;
			p.internal = internal;
		}
		return !e;
	}
	if (e) {
		set_error(c, e);
		return false;
	}
	set_level_3d(*texture_of(c, GL_TEXTURE_3D), level, internal, w, h, d, border, image);
	return true;
}

// glTexImage3D
static void tex_image_3d(Context *c, uint32 target, int level, uint32 internal, int w, int h, int d, int border,
	uint32 format, uint32 type, uint32 pixels)
{
	if (target != GL_TEXTURE_3D && target != GL_PROXY_TEXTURE_3D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	bool big;
	const uint32 size_error = level_error_3d(level, internal, w, h, d, border, big);
	if (!(size_error && target == GL_PROXY_TEXTURE_3D && big)) {
		if (const uint32 e = size_error ? size_error : tex_format_error(format, type)) {
			set_error(c, e);
			return;
		}
	}
	// A compressed internal format becomes its base format: no 3D image is kept compressed
	internal = stored_internal_format(internal, 3, border);
	std::vector<uint32> image;
	const bool given = !size_error && target == GL_TEXTURE_3D && pixels != 0
		&& unpack_volume(c, pixels, w, h, d, format, type, texture_base_format(internal), image);
	tex_image_3d_argb(c, target, level, internal, w, h, d, border, given ? &image[0] : NULL);
}

// Writes a box of a level, counted from inside its border, into the image
// kept and, where the GPU texture has the level, into that
void tex_box_argb(Context *c, int level, int x, int y, int z, int w, int h, int d, const uint32 *image)
{
	Texture &t = *texture_of(c, GL_TEXTURE_3D);
	const int b = t.level_border[level];
	const int lw = t.level_w[level], lh = t.level_h[level];
	std::vector<uint32> &kept = t.bordered[level];
	for (int k = 0; k < d; k++)
		for (int j = 0; j < h; j++)
			memcpy(&kept[((size_t)(z + b + k) * lh + (y + b + j)) * lw + x + b], image + ((size_t)k * h + j) * w, (size_t)w * 4);
	t.atlas_stale = true;
	if (t.stale || !t.gpu || level < t.gpu_base || level >= t.gpu_base + t.levels)
		return;
	// What is inside the border goes on to the GPU
	const int iw = lw - 2 * b, ih = lh - 2 * b, id = t.level_d[level] - 2 * b;
	const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, z0 = z < 0 ? 0 : z;
	const int x1 = x + w > iw ? iw : x + w, y1 = y + h > ih ? ih : y + h, z1 = z + d > id ? id : z + d;
	if (x1 > x0 && y1 > y0 && z1 > z0)
		upload_box(t, level, x0, y0, z0, x1 - x0, y1 - y0, z1 - z0);
}

// What is wrong with a box of a level for glTexSubImage3D and its kin
// (OpenGL 1.2.1, 3.8.2), or GL_NO_ERROR
static uint32 box_error(Context *c, uint32 target, int level, int x, int y, int z, int w, int h, int d)
{
	if (target != GL_TEXTURE_3D)
		return GL_INVALID_ENUM;
	if (level < 0 || level >= MAX_LEVELS)
		return GL_INVALID_VALUE;
	const Texture &t = *texture_of(c, GL_TEXTURE_3D);
	if (t.level_w[level] == 0)
		return GL_INVALID_OPERATION;
	const int b = t.level_border[level];
	if (w < 0 || h < 0 || d < 0 || x < -b || y < -b || z < -b || x + w > t.level_w[level] - b
			|| y + h > t.level_h[level] - b || z + d > t.level_d[level] - b)
		return GL_INVALID_VALUE;
	return GL_NO_ERROR;
}

// glTexSubImage3D
static void tex_sub_image_3d(Context *c, uint32 target, int level, int x, int y, int z, int w, int h, int d,
	uint32 format, uint32 type, uint32 pixels)
{
	uint32 e = box_error(c, target, level, x, y, z, w, h, d);
	if (!e)
		e = tex_format_error(format, type);
	if (e) {
		set_error(c, e);
		return;
	}
	if (w == 0 || h == 0 || d == 0 || pixels == 0)
		return;
	const Texture &t = *texture_of(c, GL_TEXTURE_3D);
	std::vector<uint32> image;
	if (unpack_volume(c, pixels, w, h, d, format, type, texture_base_format(t.level_internal[level]), image))
		tex_box_argb(c, level, x, y, z, w, h, d, &image[0]);
}

// glCopyTexSubImage3D: a rectangle of the read buffer into one image of a level
static void copy_tex_sub_image_3d(Context *c, uint32 target, int level, int xoff, int yoff, int zoff, int x, int y, int w, int h)
{
	// The 2D convolution filter is met here too (3.6.5), and what it leaves is what is written
	const int w0 = w, h0 = h;
	if (w >= 0 && h >= 0)
		gl_imaging::convolved_size(c->a.img, c->img, 2, w, h);
	if (const uint32 e = box_error(c, target, level, xoff, yoff, zoff, w, h, 1)) {
		set_error(c, e);
		return;
	}
	if (w == 0 || h == 0)
		return;
	std::vector<uint8> inside;
	if (!read_colors(c, x, y, w0, h0, c->colors, inside))
		return;
	std::vector<uint32> image;
	if (!copied_pixels(c, w0, h0, 2, texture_base_format(texture_of(c, GL_TEXTURE_3D)->level_internal[level]), image))
		return;
	tex_box_argb(c, level, xoff, yoff, zoff, w, h, 1, &image[0]);
}

// glGetTexImage of GL_TEXTURE_3D: the level's images, border included, one
// after another as GL_PACK_IMAGE_HEIGHT and GL_PACK_SKIP_IMAGES place them.
// What a texture gives as red, green, blue and alpha is OpenGL 1.2.1's
// table 6.1: luminance and intensity as red alone, alpha only where the
// base format has it.
void get_tex_image_3d(Context *c, const Arg *a)
{
	const uint32 format = a[2].u, type = a[3].u, pixels = a[4].u;
	const int level = (int32)a[1].u;
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (const uint32 e = tex_format_error(format, type)) {
		set_error(c, e);
		return;
	}
	const Texture &t = *texture_of(c, GL_TEXTURE_3D);
	const int w = t.level_w[level], h = t.level_h[level], d = t.level_d[level];
	if (w == 0 || pixels == 0)
		return;
	const uint32 base = texture_base_format(t.level_internal[level]);
	const gl_image::Layout l = gl_image::layout(pack_store(c->ca), w, h, format, type);
	const uint32 rows = c->ca.pack_image_height > 0 ? (uint32)c->ca.pack_image_height : (uint32)h;
	const uint64 image_bytes = gl_image::extent_mul(l.row_bytes, rows);
	std::vector<float> &rgba = c->colors;
	rgba.resize((size_t)w * h * 4);
	for (int k = 0; k < d; k++) {
		const uint32 *src = &t.bordered[level][(size_t)k * w * h];
		for (size_t i = 0; i < (size_t)w * h; i++) {
			float *p = &rgba[i * 4];
			gl_image::from_argb(src[i], p);
			if (base == GL_ALPHA)
				p[0] = 0;
			if (base != GL_RGB && base != GL_RGBA)
				p[1] = p[2] = 0;
			if (base == GL_LUMINANCE || base == GL_INTENSITY || base == GL_RGB)
				p[3] = 1;
		}
		const uint64 at = gl_image::extent_mul((uint64)(uint32)c->ca.pack_skip_images + k, image_bytes);
		if (pixels + at >= gl_image::BEYOND) {
			not_readable();
			return;
		}
		store_colors(c, &rgba[0], NULL, w, h, format, type, pixels + (uint32)at, false);
	}
}

static inline int I(const Arg &a)
{
	return (int32)a.u;
}

static uint32 on_TexImage3D(Context *c, int, const Arg *a)
{
	tex_image_3d(c, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), I(a[5]), I(a[6]), a[7].u, a[8].u, a[9].u);
	return 0;
}

static uint32 on_TexSubImage3D(Context *c, int, const Arg *a)
{
	tex_sub_image_3d(c, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[4]), I(a[5]), I(a[6]), I(a[7]), a[8].u, a[9].u, a[10].u);
	return 0;
}

static uint32 on_CopyTexSubImage3D(Context *c, int, const Arg *a)
{
	copy_tex_sub_image_3d(c, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[4]), I(a[5]), I(a[6]), I(a[7]), I(a[8]));
	return 0;
}

// The glGet names of the 1.2-era state that the texture files keep
int get_tex12_state(Context *c, uint32 pname, double *v, bool &unit)
{
	const TexUnit &tu = c->a.tu[c->active_unit];
	switch (pname) {
	// EXT_secondary_color and OpenGL 1.2's separate specular colour
	case GL_CURRENT_SECONDARY_COLOR_EXT:
		for (int i = 0; i < 3; i++)
			v[i] = c->a.secondary[i];
		v[3] = 0;
		unit = true;
		return 4;
	case GL_SECONDARY_COLOR_ARRAY_SIZE_EXT: v[0] = c->ca.secondary.size; return 1;
	case GL_SECONDARY_COLOR_ARRAY_TYPE_EXT: v[0] = c->ca.secondary.type; return 1;
	case GL_SECONDARY_COLOR_ARRAY_STRIDE_EXT: v[0] = c->ca.secondary.stride; return 1;
	case GL_LIGHT_MODEL_COLOR_CONTROL:
		v[0] = c->a.lit.separate_specular ? GL_SEPARATE_SPECULAR_COLOR : GL_SINGLE_COLOR;
		return 1;
	case GL_TEXTURE_BINDING_3D: v[0] = tu.bound_3d; return 1;
	case GL_MAX_3D_TEXTURE_SIZE: v[0] = MAX_3D_TEXTURE_SIZE; return 1;
	case GL_UNPACK_IMAGE_HEIGHT: v[0] = c->ca.unpack_image_height; return 1;
	case GL_UNPACK_SKIP_IMAGES: v[0] = c->ca.unpack_skip_images; return 1;
	case GL_PACK_IMAGE_HEIGHT: v[0] = c->ca.pack_image_height; return 1;
	case GL_PACK_SKIP_IMAGES: v[0] = c->ca.pack_skip_images; return 1;
	}
	return 0;
}

// EXT_texture3D's names for the three calls: each is the OpenGL 1.2 call,
// made again under that name so that its checks run and a display list
// keeps it as that call does (these names are in unlisted_calls)
static uint32 on_3DEXT(Context *c, int f, const Arg *a)
{
	return ContextCall(c, f == F_glTexImage3DEXT ? F_glTexImage3D : f == F_glTexSubImage3DEXT ? F_glTexSubImage3D
		: F_glCopyTexSubImage3D, a);
}

const CallEntry texture3d_calls[] = {
	{F_glTexImage3D, on_TexImage3D},
	{F_glTexSubImage3D, on_TexSubImage3D},
	{F_glCopyTexSubImage3D, on_CopyTexSubImage3D},
	{F_glTexImage3DEXT, on_3DEXT},
	{F_glTexSubImage3DEXT, on_3DEXT},
	{F_glCopyTexSubImage3DEXT, on_3DEXT},
	{-1, NULL}
};

}	// namespace gl
