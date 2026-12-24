// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// A 3D texture's border under GL_CLAMP and a linear filter (OpenGL 1.2.1,
// 3.8.4 and 3.8.5 with three coordinates), its colour or the images' own
// border texels, and a 1D or 2D texture's base level with a border. The
// values wanted are worked out by hand from the weights of 3.8.5. gltest
// draws the same against a reference of every pixel, on a GPU.
// Included by test_gl12.cpp.

static uint32 all_red(int, int, int) { return 0xff0000ff; }

// Red inside, green in the border texels: an image of 6 by 6 by 6
static uint32 green_border(int x, int y, int z)
{
	return x == 0 || x == 5 || y == 0 || y == 5 || z == 0 || z == 5 ? 0x00ff00ff : 0xff0000ffu;
}

static uint32 blue_border_4(int x, int y, int z)
{
	return x == 0 || x == 3 || y == 0 || y == 3 || z == 0 || z == 3 ? 0x0000ffff : 0xffffffffu;
}

static void wrap_3d(uint32 s, uint32 t, uint32 r)
{
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_WRAP_S, s);
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_WRAP_T, t);
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_WRAP_R, r);
}

static void border_check(const char *what, float r, int x, int y, uint32 want)
{
	clear();
	quad_r(r);
	check_pixel(what, x, y, want);
}

static void borders_tests()
{
	C(glMatrixMode, (uint32)GL_MODELVIEW);
	C(glLoadIdentity);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glTexEnvi, (uint32)GL_TEXTURE_ENV, (uint32)GL_TEXTURE_ENV_MODE, (uint32)GL_REPLACE);
	C(glEnable, (uint32)GL_TEXTURE_3D);

	// 4 by 4 by 4 texels of red, a blue border colour. The window is 64 by
	// 48: the first pixel's centre is 1/32 of a texel in, so the border has
	// 0.5 - 1/32 of it (3.8.5: the two texels about u - 1/2).
	const uint32 name = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_3D, name);
	C(glTexImage3D, (uint32)GL_TEXTURE_3D, 0, (uint32)GL_RGBA, 4, 4, 4, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, volume(4, 4, 4, all_red));
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR);
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_MAG_FILTER, (uint32)GL_LINEAR);
	C(glTexParameterfv, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_BORDER_COLOR, floats({0, 0, 1, 1}));
	wrap_3d(GL_CLAMP, GL_CLAMP, GL_CLAMP);
	check_error("a 3D texture with GL_CLAMP and a border colour", GL_NO_ERROR);
	border_check("3D GL_CLAMP, GL_LINEAR: inside, the texels alone", 0.5f, 32, 24, 0xff0000);
	border_check("...at the edge on s, the border colour mixed in", 0.5f, 0, 24, 0x870077);
	border_check("...and at the other edge", 0.5f, 63, 24, 0x870077);
	border_check("...at the edge on t (1/24 of a texel in)", 0.5f, 32, 0, 0x8a0075);
	border_check("...at r = 0: half the border", 0.0f, 32, 24, 0x800080);
	border_check("...at r = 1", 1.0f, 32, 24, 0x800080);
	border_check("...r past the texture is clamped first: still half", 3.0f, 32, 24, 0x800080);
	border_check("...in a corner on s and r", 0.0f, 0, 24, 0x4400bb);
	wrap_3d(GL_CLAMP, GL_CLAMP, GL_REPEAT);
	border_check("GL_REPEAT on r: no border there", 0.0f, 32, 24, 0xff0000);
	border_check("...but still on s", 0.0f, 0, 24, 0x870077);
	wrap_3d(GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP);
	border_check("GL_CLAMP on r alone", 0.0f, 0, 24, 0x800080);
	wrap_3d(GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE);
	border_check("GL_CLAMP_TO_EDGE: never the border", 0.0f, 0, 0, 0xff0000);
	wrap_3d(GL_CLAMP, GL_CLAMP, GL_CLAMP);
	nearest(GL_TEXTURE_3D);
	border_check("GL_CLAMP under GL_NEAREST: never the border", 0.0f, 0, 0, 0xff0000);

	// The images' own border texels, green, in place of the colour
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR);
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_MAG_FILTER, (uint32)GL_LINEAR);
	C(glTexImage3D, (uint32)GL_TEXTURE_3D, 0, (uint32)GL_RGBA, 6, 6, 6, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		volume(6, 6, 6, green_border));
	check_error("a 3D image with a border", GL_NO_ERROR);
	border_check("3D border texels: inside, the texels", 0.5f, 32, 24, 0xff0000);
	border_check("...at the edge on s, the border texels", 0.5f, 0, 24, 0x877700);
	border_check("...at r = 0", 0.0f, 32, 24, 0x808000);
	border_check("...in a corner on s and r", 0.0f, 0, 24, 0x44bb00);
	// A part of the level changed: the picture follows
	C(glTexSubImage3D, (uint32)GL_TEXTURE_3D, 0, -1, -1, -1, 6, 6, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		volume(6, 6, 1, blue_border_4));
	check_error("glTexSubImage3D over the border texels of the first slice", GL_NO_ERROR);
	border_check("...the border texels at r = 0 are the new ones", 0.0f, 32, 24, 0x800080);
	border_check("...those at r = 1 the old", 1.0f, 32, 24, 0x808000);
	wrap_3d(GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE);
	border_check("border texels under GL_CLAMP_TO_EDGE: not sampled", 0.0f, 0, 0, 0xff0000);

	// A base level of 1 with border texels: 2 by 2 by 2 of white in a blue
	// border under a 4 by 4 by 4 level of red in green. The first pixel is
	// 1/64 of a texel in.
	wrap_3d(GL_CLAMP, GL_CLAMP, GL_CLAMP);
	C(glTexImage3D, (uint32)GL_TEXTURE_3D, 1, (uint32)GL_RGBA, 4, 4, 4, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		volume(4, 4, 4, blue_border_4));
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	border_check("3D base level 1 with border texels: that level's texels", 0.5f, 32, 24, 0xffffff);
	border_check("...and that level's border", 0.5f, 0, 24, 0x8484ff);
	C(glTexParameteri, (uint32)GL_TEXTURE_3D, (uint32)GL_TEXTURE_BASE_LEVEL, 0);
	border_check("...base level 0 again: level 0's", 0.5f, 0, 24, 0x877700);
	C(glDisable, (uint32)GL_TEXTURE_3D);
	C(glDeleteTextures, 1, bytes({(uint8)(name >> 24), (uint8)(name >> 16), (uint8)(name >> 8), (uint8)name}));

	// 2D: a base level of 1 under GL_CLAMP and GL_LINEAR. Level 0 red, level
	// 1 (2 by 2) green; the border colour blue. The first pixel is 1/64 of a
	// texel of level 1 in: the border has 0.5 - 1/64.
	C(glEnable, (uint32)GL_TEXTURE_2D);
	const uint32 flat = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, flat);
	level_2d(0, 4, GL_RGBA, 255, 0, 0);
	level_2d(1, 2, GL_RGBA, 0, 255, 0);
	level_2d(2, 1, GL_RGBA, 255, 255, 255);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MAG_FILTER, (uint32)GL_LINEAR);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_WRAP_S, (uint32)GL_CLAMP);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_WRAP_T, (uint32)GL_CLAMP);
	C(glTexParameterfv, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BORDER_COLOR, floats({0, 0, 1, 1}));
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_BASE_LEVEL, 1);
	border_check("2D base level 1, GL_CLAMP, GL_LINEAR: the base level's texels", 0, 32, 24, 0x00ff00);
	border_check("...and the border by the base level's size", 0, 0, 24, 0x00837c);
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR_MIPMAP_NEAREST);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_LOD, 1.0);
	// One texel: the pixel's centre is 1/128 and 1/96 past its middle, where the border begins
	border_check("...GL_TEXTURE_MIN_LOD 1: the level after the base level", 0, 32, 24, 0xfafaff);
	C(glTexParameterf, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_LOD, -1000.0);
	// With border texels: level 1 is 4 by 4 with its border, white in blue
	std::vector<uint8> image;
	for (int i = 0; i < 16; i++) {
		const bool edge = i % 4 == 0 || i % 4 == 3 || i < 4 || i >= 12;
		image.push_back(edge ? 0 : 255); image.push_back(edge ? 0 : 255); image.push_back(255); image.push_back(255);
	}
	C(glTexParameteri, (uint32)GL_TEXTURE_2D, (uint32)GL_TEXTURE_MIN_FILTER, (uint32)GL_LINEAR);
	C(glTexImage2D, (uint32)GL_TEXTURE_2D, 1, (uint32)GL_RGBA, 4, 4, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, bytes(image));
	border_check("2D base level 1 with border texels: that level's texels", 0, 32, 24, 0xffffff);
	border_check("...and its border texels", 0, 0, 24, 0x8484ff);
	C(glDisable, (uint32)GL_TEXTURE_2D);
	check_error("borders: no error left", GL_NO_ERROR);
}
