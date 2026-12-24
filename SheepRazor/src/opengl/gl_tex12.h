/*
 *  gl_tex12.h - What the texture files have for each other
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver. GNU General Public License, version 2 or later.
 *
 *  gl_texture.cpp holds 1D and 2D textures, gl_texture3d.cpp the 3D
 *  textures of OpenGL 1.2 and gl_compressed.cpp the compressed images of
 *  ARB_texture_compression.
 */

#ifndef GL_TEX12_H
#define GL_TEX12_H

#include "gl_calls.h"

namespace gl {

// --- gl_texture.cpp ---

// The texture a target names on the active unit; NULL for a target that
// has none (a proxy, or no target at all)
Texture *texture_of(Context *c, uint32 target);

// The guest's image as 0xAARRGGBB in a texture's base format; false if the
// memory is not the guest's. The caller has checked the format and type.
bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out,
	int dims = 0);

// The error of an image's format and type for a texture, or GL_NO_ERROR
uint32 tex_format_error(uint32 format, uint32 type);

// The pixels read into c->colors (read_colors), through the pixel transfer, as a texture's
bool copied_pixels(Context *c, int w, int h, int dims, uint32 base, std::vector<uint32> &image);

// A 2D texture's level from an image already 0xAARRGGBB (NULL: none), and
// a rectangle of one: for gl_compressed.cpp, which has checked everything
void tex_level_argb(Context *c, Texture &t, int level, uint32 internal, int w, int h, int border, const uint32 *image);
void tex_rect_argb(Texture &t, int level, int x, int y, int w, int h, const uint32 *image);
void tex_base_level_changed(Texture &t);	// A 1D or 2D texture's base format, from its base level


// --- gl_texture3d.cpp ---

Texture *find_texture_3d(Context *c, uint32 name);	// Name 0 is the default 3D texture
// The 3D texture as it is to be drawn: its GPU texture made from the levels
// that count. False where it is not complete (OpenGL 1.2, 3.8.10).
bool volume_ready(Context *c, Texture &t);
void *volume_atlas(Texture &t);		// A 3D texture's levels with their border texels, in one image; NULL for none
// glGetTexImage of GL_TEXTURE_3D
void get_tex_image_3d(Context *c, const Arg *a);
// glTexImage3D and glTexSubImage3D with images already 0xAARRGGBB, for
// gl_compressed.cpp; as tex_image_argb and tex_rect_argb
bool tex_image_3d_argb(Context *c, uint32 target, int level, uint32 internal, int w, int h, int d, int border,
	const uint32 *image);
void tex_box_argb(Context *c, int level, int x, int y, int z, int w, int h, int d, const uint32 *image);
// What a new level of a 3D texture may be: GL_NO_ERROR if it may. 'big'
// says that only its size is against it.
uint32 level_error_3d(int level, uint32 internal, int w, int h, int d, int border, bool &big);

// The values a 1.2-era glGet name has (0: it is not one); 'unit' says they
// are a colour, which glGetIntegerv scales
int get_tex12_state(Context *c, uint32 pname, double *v, bool &unit);


// --- gl_compressed.cpp ---

// The base format of a compressed internal format, or 0 for one that is not
uint32 compressed_base_format(uint32 internal);
// The internal format an image is kept in when glTexImage or glCopyTexImage
// asks for 'internal': a compressed format's base format where images are
// not kept in it (ARB_texture_compression, 3.8.1), else 'internal' itself
uint32 stored_internal_format(uint32 internal, int dims, int border);
// Whether images are kept compressed in a format, and the bytes of one then
bool compressed_format(uint32 internal);
uint32 compressed_size(uint32 internal, int w, int h);
// An image of w by h 0xAARRGGBB pixels (NULL: none given) compressed into
// 'bytes'; 'image' comes back as the bytes read
void compress_image(uint32 internal, int w, int h, uint32 *image, std::vector<uint8> &bytes);
// A level keeps the bytes it was just made from (they are taken)
void keep_compressed(Texture &t, int level, std::vector<uint8> &bytes);
// What a level keeps of how it was given, forgotten when it is given anew
void forget_compressed(Texture &t, int level);
// GL_INVALID_OPERATION where a rectangle of a compressed level is not one
// glTexSubImage2D and glCopyTexSubImage2D may write (S3TC's rules)
uint32 compressed_rect_error(const Texture &t, int level, int x, int y, int w, int h);
// New pixels for a rectangle of a compressed level: the level's bytes are
// made again where they lie, and 'image' comes back as the bytes read
void recompress_rect(Texture &t, int level, int x, int y, int w, int h, uint32 *image);
// glGet's values for the compressed formats (0: the name is not of them)
int get_compressed_state(uint32 pname, double *v);

}

#endif
