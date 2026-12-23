/*
 *  gl_compressed.cpp - OpenGL for the guest: compressed textures
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver. GNU General Public License, version 2 or later.
 */

#include "gl_tex12.h"

namespace gl {

uint32 compressed_base_format(uint32)
{
	return 0;
}

void forget_compressed(Texture &t, int level)
{
	t.level_compressed[level] = 0;
	t.level_csize[level] = 0;
	std::vector<uint8>().swap(t.compressed[level]);
}

}	// namespace gl
