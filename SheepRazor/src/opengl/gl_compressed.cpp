/*
 *  gl_compressed.cpp - OpenGL for the guest: compressed textures
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver. GNU General Public License, version 2 or later.
 *
 *  ARB_texture_compression and EXT_texture_compression_s3tc, whose calls
 *  Apple's OpenGL 1.2.4 exports and does nothing in. As the extensions'
 *  texts have them:
 *
 *  - The six generic formats (GL_COMPRESSED_RGB_ARB and the rest) are
 *    never a texture's own: an image given with one is kept in the base
 *    format, not compressed, which the ARB's text allows where the GL
 *    compresses nothing in that way. Nothing is lost of such an image.
 *  - The four S3TC formats are kept as their bytes, for 2D images with no
 *    border; in a 1D or 3D texture, or with a border, they too become
 *    their base format, as the ARB's text has it. glTexImage2D and
 *    glCopyTexImage2D compress into them (gl_s3tc.h);
 *    glCompressedTexImage2DARB takes the bytes as they are. What is drawn
 *    is those bytes decoded, so a texture draws what
 *    glGetCompressedTexImageARB gives back.
 *  - Sub-images of an S3TC level change whole blocks, by the rules of the
 *    S3TC text, from pixels (which are compressed) or from blocks.
 *
 *  The GPU's textures are 8 bits a channel either way; compressing saves
 *  no memory here.
 */

#include "gl_tex12.h"
#include "gl_guest.h"
#include "gl_s3tc.h"

namespace gl {

// --- Internal formats ---

uint32 compressed_base_format(uint32 internal)
{
	switch (internal) {
	case GL_COMPRESSED_ALPHA_ARB: return GL_ALPHA;
	case GL_COMPRESSED_LUMINANCE_ARB: return GL_LUMINANCE;
	case GL_COMPRESSED_LUMINANCE_ALPHA_ARB: return GL_LUMINANCE_ALPHA;
	case GL_COMPRESSED_INTENSITY_ARB: return GL_INTENSITY;
	case GL_COMPRESSED_RGB_ARB: case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: return GL_RGB;
	case GL_COMPRESSED_RGBA_ARB: case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
	case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
		return GL_RGBA;
	}
	return 0;
}

uint32 stored_internal_format(uint32 internal, int dims, int border)
{
	if (s3tc::is_format(internal))
		return dims == 2 && border == 0 ? internal : compressed_base_format(internal);
	const uint32 base = compressed_base_format(internal);
	return base ? base : internal;
}

bool compressed_format(uint32 internal)
{
	return s3tc::is_format(internal);
}

uint32 compressed_size(uint32 internal, int w, int h)
{
	return (uint32)s3tc::image_bytes(internal, w, h);
}

void forget_compressed(Texture &t, int level)
{
	t.level_compressed[level] = 0;
	t.level_csize[level] = 0;
	std::vector<uint8>().swap(t.compressed[level]);
}


// --- Images ---

void compress_image(uint32 internal, int w, int h, uint32 *image, std::vector<uint8> &bytes)
{
	bytes.assign(s3tc::image_bytes(internal, w, h), 0);
	if (!image)
		return;
	s3tc::encode(image, internal, w, h, &bytes[0]);
	s3tc::decode(&bytes[0], internal, w, h, image);
}

void keep_compressed(Texture &t, int level, std::vector<uint8> &bytes)
{
	t.level_compressed[level] = 1;
	t.level_csize[level] = (uint32)bytes.size();
	t.compressed[level].swap(bytes);
}

// What is wrong with a rectangle of an S3TC level as a place to write, by
// the S3TC text: it starts on a block, and ends on one or at the level's
// edge. From pixels, a rectangle from the origin may end anywhere.
static bool block_rect(const Texture &t, int level, int x, int y, int w, int h, bool pixels)
{
	const int lw = t.level_w[level], lh = t.level_h[level];
	if (x % 4 || y % 4)
		return false;
	const bool origin = pixels && x == 0 && y == 0;
	if (w % 4 && x + w != lw && !origin)
		return false;
	if (h % 4 && y + h != lh && !origin)
		return false;
	return true;
}

uint32 compressed_rect_error(const Texture &t, int level, int x, int y, int w, int h)
{
	return block_rect(t, level, x, y, w, h, true) ? GL_NO_ERROR : GL_INVALID_OPERATION;
}

// The blocks of a level that a rectangle touches, from the level's pixels
// 'image' (lw by lh), compressed again into the level's bytes
static void encode_blocks(Texture &t, int level, const uint32 *image, int x, int y, int w, int h)
{
	const uint32 format = t.level_internal[level];
	const int lw = t.level_w[level], lh = t.level_h[level], n = s3tc::block_bytes(format), across = (lw + 3) / 4;
	for (int by = y / 4 * 4; by < y + h && by < lh; by += 4)
		for (int bx = x / 4 * 4; bx < x + w && bx < lw; bx += 4) {
			uint32 texels[16];
			for (int j = 0; j < 4; j++)
				for (int i = 0; i < 4; i++) {
					const int sx = bx + i < lw ? bx + i : lw - 1, sy = by + j < lh ? by + j : lh - 1;
					texels[j * 4 + i] = image[(size_t)sy * lw + sx];
				}
			s3tc::encode_block(texels, format, &t.compressed[level][(size_t)((by / 4) * across + bx / 4) * n]);
		}
}

void recompress_rect(Texture &t, int level, int x, int y, int w, int h, uint32 *image)
{
	const uint32 format = t.level_internal[level];
	const int lw = t.level_w[level], lh = t.level_h[level];
	// The level as it is, the new pixels over it, and the blocks they touch made again
	std::vector<uint32> all((size_t)lw * lh);
	s3tc::decode(&t.compressed[level][0], format, lw, lh, &all[0]);
	for (int j = 0; j < h; j++)
		memcpy(&all[(size_t)(y + j) * lw + x], image + (size_t)j * w, (size_t)w * 4);
	encode_blocks(t, level, &all[0], x, y, w, h);
	s3tc::decode(&t.compressed[level][0], format, lw, lh, &all[0]);
	for (int j = 0; j < h; j++)
		memcpy(image + (size_t)j * w, &all[(size_t)(y + j) * lw + x], (size_t)w * 4);
}


// --- The calls ---

static bool power_of_two(int n)
{
	return n > 0 && (n & (n - 1)) == 0;
}

// glCompressedTexImage1DARB, 2DARB and 3DARB. No format is taken for 1D or
// 3D images, so those two only say what is wrong.
static void compressed_tex_image(Context *c, int dims, uint32 target, int level, uint32 internal, int w, int h, int d,
	int border, int size, uint32 data)
{
	static const uint32 real[3] = {GL_TEXTURE_1D, GL_TEXTURE_2D, GL_TEXTURE_3D};
	static const uint32 proxy[3] = {GL_PROXY_TEXTURE_1D, GL_PROXY_TEXTURE_2D, GL_PROXY_TEXTURE_3D};
	if (target != real[dims - 1] && target != proxy[dims - 1]) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	// The generic formats are no format of an image; nor is anything but
	// S3TC, which is of 2D images only
	if (!s3tc::is_format(internal) || dims != 2) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0 || d < 0 || (border != 0 && border != 1)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (border != 0) {
		set_error(c, GL_INVALID_OPERATION);		// S3TC has no borders
		return;
	}
	const bool big = w > MAX_TEXTURE_SIZE || h > MAX_TEXTURE_SIZE;
	if (target == GL_PROXY_TEXTURE_2D && big) {
		c->proxy[1][level] = ProxyLevel();
		return;
	}
	if (big || !power_of_two(w) || !power_of_two(h) || size < 0 || (size_t)size != s3tc::image_bytes(internal, w, h)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (target == GL_PROXY_TEXTURE_2D) {
		ProxyLevel &p = c->proxy[1][level];
		p = ProxyLevel();
		p.w = w;
		p.h = h;
		p.internal = internal;
		p.compressed = 1;
		p.csize = (uint32)size;
		return;
	}
	std::vector<uint8> bytes((size_t)size, 0);
	std::vector<uint32> image((size_t)w * h);
	const bool given = data != 0 && readable(data, (uint32)size);
	if (given)
		memcpy(&bytes[0], host_addr(data), (size_t)size);
	s3tc::decode(&bytes[0], internal, w, h, &image[0]);
	Texture &t = *texture_of(c, GL_TEXTURE_2D);
	tex_level_argb(c, t, level, internal, w, h, 0, &image[0]);
	keep_compressed(t, level, bytes);
}

static void compressed_tex_sub_image(Context *c, int dims, uint32 target, int level, int x, int y, int w, int h, int d,
	uint32 format, int size, uint32 data)
{
	static const uint32 real[3] = {GL_TEXTURE_1D, GL_TEXTURE_2D, GL_TEXTURE_3D};
	if (target != real[dims - 1]) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (!s3tc::is_format(format) || dims != 2) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0 || d < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	Texture &t = *texture_of(c, GL_TEXTURE_2D);
	// No conversion: the blocks are of the level's own format
	if (!t.level_compressed[level] || t.level_internal[level] != format) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	const int lw = t.level_w[level], lh = t.level_h[level];
	if (x < 0 || y < 0 || x + w > lw || y + h > lh) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (!block_rect(t, level, x, y, w, h, false)) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	if (size < 0 || (size_t)size != s3tc::image_bytes(format, w, h)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (w == 0 || h == 0 || data == 0 || !readable(data, (uint32)size))
		return;
	const int n = s3tc::block_bytes(format), across = (lw + 3) / 4, bw = (w + 3) / 4, bh = (h + 3) / 4;
	const uint8 *src = host_addr(data);
	for (int j = 0; j < bh; j++)
		memcpy(&t.compressed[level][(size_t)((y / 4 + j) * across + x / 4) * n], src + (size_t)j * bw * n, (size_t)bw * n);
	std::vector<uint32> image((size_t)w * h);
	s3tc::decode(src, format, w, h, &image[0]);
	tex_rect_argb(t, level, x, y, w, h, &image[0]);
}

static inline int I(const Arg &a)
{
	return (int32)a.u;
}

static uint32 on_CompressedTexImage(Context *c, int f, const Arg *a)
{
	if (f == F_glCompressedTexImage1DARB)
		compressed_tex_image(c, 1, a[0].u, I(a[1]), a[2].u, I(a[3]), 1, 1, I(a[4]), I(a[5]), a[6].u);
	else if (f == F_glCompressedTexImage2DARB)
		compressed_tex_image(c, 2, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), 1, I(a[5]), I(a[6]), a[7].u);
	else
		compressed_tex_image(c, 3, a[0].u, I(a[1]), a[2].u, I(a[3]), I(a[4]), I(a[5]), I(a[6]), I(a[7]), a[8].u);
	return 0;
}

static uint32 on_CompressedTexSubImage(Context *c, int f, const Arg *a)
{
	if (f == F_glCompressedTexSubImage1DARB)
		compressed_tex_sub_image(c, 1, a[0].u, I(a[1]), I(a[2]), 0, I(a[3]), 1, 1, a[4].u, I(a[5]), a[6].u);
	else if (f == F_glCompressedTexSubImage2DARB)
		compressed_tex_sub_image(c, 2, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[4]), I(a[5]), 1, a[6].u, I(a[7]), a[8].u);
	else
		compressed_tex_sub_image(c, 3, a[0].u, I(a[1]), I(a[2]), I(a[3]), I(a[5]), I(a[6]), I(a[7]), a[8].u, I(a[9]), a[10].u);
	return 0;
}

// glGetCompressedTexImageARB: the level's bytes as they are kept
static uint32 on_GetCompressedTexImage(Context *c, int, const Arg *a)
{
	const uint32 target = a[0].u;
	const int level = I(a[1]);
	if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D && target != GL_TEXTURE_3D) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (level < 0 || level >= MAX_LEVELS) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	const Texture &t = *texture_of(c, target);
	if (!t.level_compressed[level]) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	const std::vector<uint8> &bytes = t.compressed[level];
	if (a[2].u && !bytes.empty() && in_ram(a[2].u, (uint32)bytes.size()))
		memcpy(host_addr(a[2].u), &bytes[0], bytes.size());
	return 0;
}

// The formats glGet names: those a program can use knowing only what
// ARB_texture_compression says. DXT1 with its bit of alpha is not one.
int get_compressed_state(uint32 pname, double *v)
{
	if (pname == GL_NUM_COMPRESSED_TEXTURE_FORMATS_ARB) {
		v[0] = 3;
		return 1;
	}
	if (pname == GL_COMPRESSED_TEXTURE_FORMATS_ARB) {
		v[0] = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
		v[1] = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
		v[2] = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
		return 3;
	}
	return 0;
}

const CallEntry compressed_calls[] = {
	{F_glCompressedTexImage1DARB, on_CompressedTexImage},
	{F_glCompressedTexImage2DARB, on_CompressedTexImage},
	{F_glCompressedTexImage3DARB, on_CompressedTexImage},
	{F_glCompressedTexSubImage1DARB, on_CompressedTexSubImage},
	{F_glCompressedTexSubImage2DARB, on_CompressedTexSubImage},
	{F_glCompressedTexSubImage3DARB, on_CompressedTexSubImage},
	{F_glGetCompressedTexImageARB, on_GetCompressedTexImage},
	{-1, NULL}
};

}	// namespace gl
