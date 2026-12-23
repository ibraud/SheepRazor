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
bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out);

// The error of an image's format and type for a texture, or GL_NO_ERROR
uint32 tex_format_error(uint32 format, uint32 type);

// The pixels read into c->colors (read_colors), through the pixel transfer, as a texture's
void copied_pixels(Context *c, size_t pixels, uint32 base, std::vector<uint32> &image);

// glTexImage1D or glTexImage2D with an image already 0xAARRGGBB (NULL: none):
// for gl_compressed.cpp. The arguments are checked as glTexImage's are, but
// for the format and type. False if the level was not made.
bool tex_image_argb(Context *c, int dims, uint32 target, int level, uint32 internal, int w, int h, int border,
	const uint32 *image);
// A level's rectangle from an image that is 0xAARRGGBB; the caller has checked everything
void tex_rect_argb(Context *c, int dims, uint32 target, int level, int x, int y, int w, int h, const uint32 *image);


// --- gl_texture3d.cpp ---

Texture *find_texture_3d(Context *c, uint32 name);	// Name 0 is the default 3D texture
// The 3D texture as it is to be drawn: its GPU texture made from the levels
// that count. False where it is not complete (OpenGL 1.2, 3.8.10).
bool volume_ready(Context *c, Texture &t);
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
// What a level keeps of how it was given, forgotten when it is given anew
void forget_compressed(Texture &t, int level);

}

#endif
