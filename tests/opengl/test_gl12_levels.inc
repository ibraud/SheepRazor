// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// 1D and 2D textures' level parameters: OpenGL 1.2.1, sections 3.8.3
// (GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL, GL_TEXTURE_MIN_LOD,
// GL_TEXTURE_MAX_LOD), 3.8.5 and 3.8.10. The software GPU takes the level
// of detail as 0, so what is seen here is the range it is kept in; gltest
// draws the same on a GPU that works one out.
// Included by test_gl12.cpp.

// A level of the bound 2D texture: 'size' texels square of one colour
static void level_2d(int level, int size, uint32 internal, uint8 r, uint8 g, uint8 b, uint8 a = 255)
{
	std::vector<uint8> image;
	for (int i = 0; i < size * size; i++) {
		image.push_back(r); image.push_back(g); image.push_back(b); image.push_back(a);
	}
	C(glTexImage2D, (uint32)GL_TEXTURE_2D, level, internal, size, size, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, bytes(image));
}

static void levels_check(const char *what, uint32 want)
{
	clear();
	quad_r(0);
	check_pixel(what, 32, 24, want);
}

static void levels_tests()
{
	C(glMatrixMode, (uint32)GL_MODELVIEW);
	C(glLoadIdentity);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glTexEnvi, (uint32)GL_TEXTURE_ENV, (uint32)GL_TEXTURE_ENV_MODE, (uint32)GL_REPLACE);
	C(glEnable, (uint32)GL_TEXTURE_2D);

	// Red, green and blue levels
	const uint32 name = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, name);
	nearest(GL_TEXTURE_2D);
	level_2d(0, 4, GL_RGBA, 255, 0, 0);
	level_2d(1, 2, GL_RGBA, 0, 255, 0);
	level_2d(2, 1, GL_RGBA, 0, 0, 255);
	check("a 2D texture's GL_TEXTURE_BASE_LEVEL starts at 0", tex_int(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL) == 0);
	check("...and its GL_TEXTURE_MAX_LEVEL at 1000", tex_int(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL) == 1000);
	levels_check("base level 0: level 0 is drawn", 0xff0000);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	check_error("glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL)", GL_NO_ERROR);
	levels_check("base level 1, GL_NEAREST: level 1 is drawn", 0x00ff00);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 2);
	levels_check("base level 2", 0x0000ff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 3);
	levels_check("a base level with no image: the unit is off (3.8.10)", 0xffffff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 500);
	levels_check("...and one past every level", 0xffffff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, -1);
	check_error("a base level below 0: GL_INVALID_VALUE", GL_INVALID_VALUE);

	// With mipmaps: the level of detail (0 here) is counted from the base level
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_NEAREST_MIPMAP_NEAREST);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	levels_check("base level 1, mipmapped: level 1", 0x00ff00);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_LOD, 1.0);
	levels_check("...GL_TEXTURE_MIN_LOD 1: the level after the base level", 0x0000ff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MAX_LEVEL, 1);
	levels_check("...GL_TEXTURE_MAX_LEVEL 1: no level past it", 0x00ff00);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MAX_LEVEL, 1000);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 0);
	levels_check("base level 0, GL_TEXTURE_MIN_LOD 1: level 1", 0x00ff00);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_LOD, 2.0);
	levels_check("GL_TEXTURE_MIN_LOD 2: level 2", 0x0000ff);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MAX_LOD, 1.0);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_LOD, -1000.0);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MAX_LOD, 1000.0);
	levels_check("the range as it started: level 0", 0xff0000);

	// The attribute stack takes the base level back
	C(glPushAttrib, 0x00040000);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 2);
	C(glPopAttrib);
	levels_check("glPopAttrib(GL_TEXTURE_BIT): base level 0 again", 0xff0000);

	// A texture with no level 0: complete from its base level on
	const uint32 upper = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, upper);
	nearest(GL_TEXTURE_2D);
	level_2d(1, 2, GL_RGBA, 0, 255, 0);
	level_2d(2, 1, GL_RGBA, 0, 0, 255);
	levels_check("no level 0, base level 0: the unit is off", 0xffffff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	levels_check("no level 0, base level 1: level 1", 0x00ff00);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR_MIPMAP_LINEAR);
	levels_check("...with mipmaps too", 0x00ff00);

	// The base format is the base level's: GL_DECAL of a texture of alpha
	// alone leaves the colour, of GL_RGB puts the texture's
	const uint32 mixed = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, mixed);
	nearest(GL_TEXTURE_2D);
	level_2d(0, 2, GL_ALPHA, 255, 0, 0);
	level_2d(1, 1, GL_RGB, 0, 255, 0);
	C(glTexEnvi, (uint32)GL_TEXTURE_ENV, (uint32)GL_TEXTURE_ENV_MODE, (uint32)GL_DECAL);
	levels_check("GL_DECAL, a base level of alpha: the colour stays", 0xffffff);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	levels_check("...a base level of GL_RGB: the texture's colour", 0x00ff00);
	C(glTexEnvi, (uint32)GL_TEXTURE_ENV, (uint32)GL_TEXTURE_ENV_MODE, (uint32)GL_MODULATE);

	// A 1D texture the same
	const uint32 line = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_1D, line);
	nearest(GL_TEXTURE_1D);
	C(glTexImage1D, (uint32)GL_TEXTURE_1D, 0, (uint32)GL_RGBA, 2, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		bytes({255, 0, 0, 255, 255, 0, 0, 255}));
	C(glTexImage1D, (uint32)GL_TEXTURE_1D, 1, (uint32)GL_RGBA, 1, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		bytes({0, 0, 255, 255}));
	C(glDisable, (uint32)GL_TEXTURE_2D);
	C(glEnable, (uint32)GL_TEXTURE_1D);
	levels_check("a 1D texture, base level 0", 0xff0000);
	C(glTexParameteri, (uint32)GL_TEXTURE_1D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	levels_check("a 1D texture, base level 1", 0x0000ff);
	C(glDisable, (uint32)GL_TEXTURE_1D);

	// GL_CLAMP_TO_EDGE (3.8.4) for both
	C(glTexParameteri, (uint32)GL_TEXTURE_1D, (uint32)GL_TEXTURE_WRAP_S, (uint32)GL_CLAMP_TO_EDGE_SGIS);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_WRAP_T, (uint32)GL_CLAMP_TO_EDGE_SGIS);
	check_error("GL_CLAMP_TO_EDGE for a 1D and a 2D texture", GL_NO_ERROR);
	check("...is taken", tex_int(GL_TEXTURE_1D, GL_TEXTURE_WRAP_S) == GL_CLAMP_TO_EDGE_SGIS
		&& tex_int(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T) == GL_CLAMP_TO_EDGE_SGIS);
	check_error("the level tests", GL_NO_ERROR);
}
