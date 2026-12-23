// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The 1.2-era features on the GPU: 3D textures (OpenGL 1.2.1, 3.8), and the
// rest as they come. Included by gltest.cpp. What is wanted is worked out
// from the specification; tests/opengl/test_gl12.cpp draws the same on the
// software GPU.

enum {
	GL12_TEXTURE_3D = 0x806f, GL12_TEXTURE_WRAP_R = 0x8072, GL12_CLAMP_TO_EDGE = 0x812f, GL12_REPEAT = 0x2901,
	GL12_TEXTURE_MIN_LOD = 0x813a, GL12_TEXTURE_MAX_LOD = 0x813b, GL12_TEXTURE_BASE_LEVEL = 0x813c,
	GL12_TEXTURE_MAX_LEVEL = 0x813d, GL12_NEAREST_MIPMAP_LINEAR = 0x2702, GL12_LINEAR_MIPMAP_LINEAR = 0x2703,
	GL12_LUMINANCE = 0x1909,
	GL12_AMBIENT = 0x1200, GL12_DIFFUSE = 0x1201, GL12_SPECULAR = 0x1202, GL12_EMISSION = 0x1600, GL12_SHININESS = 0x1601
};

// The picture's pixel at (x, y), read with glReadPixels, against what is wanted
static void gl12_expect(const char *what, int x, int y, uint32 want, int tolerance = 3)
{
	const uint32 got = read_pixel(x, y);
	bool ok = true;
	for (int shift = 0; shift < 24; shift += 8) {
		const int d = (int)((got >> shift) & 0xff) - (int)((want >> shift) & 0xff);
		if (d < -tolerance || d > tolerance)
			ok = false;
	}
	checks++;
	printf("%s  %-46s at %2d,%2d: %06x%s\n", ok ? "ok  " : "FAIL", what, x, y, got, ok ? "" : " (wrong)");
	if (!ok) {
		printf("      wanted %06x\n", want);
		failures++;
	}
}

// One level of a 3D texture, w by h by d RGBA texels: the texel at (x, y, z) from f
static void volume_level(int level, int w, int h, int d, uint32 (*f)(int x, int y, int z))
{
	const uint32 data = alloc(4 * w * h * d);
	for (int z = 0; z < d; z++)
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
				WriteMacInt32(data + 4 * ((z * h + y) * w + x), f(x, y, z));
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexImage3D, GL12_TEXTURE_3D, level, GL_RGBA, w, h, d, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
}

static uint32 gl12_slices(int, int, int z)
{
	static const uint32 c[4] = {0xff0000ff, 0x00ff00ff, 0x0000ffff, 0xffffffff};
	return c[z & 3];
}
static uint32 gl12_red(int, int, int) { return 0xff0000ff; }
static uint32 gl12_green(int, int, int) { return 0x00ff00ff; }
static uint32 gl12_blue(int, int, int) { return 0x0000ffff; }

// A quad over the window: s and t from 0 to 'span', r the same at every corner
static void quad_str(float span, float r)
{
	C(glBegin, GL_QUADS);
	C(glTexCoord3f, 0.0f, 0.0f, r); C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glTexCoord3f, span, 0.0f, r); C(glVertex3f, 1.0f, -1.0f, 0.0f);
	C(glTexCoord3f, span, span, r); C(glVertex3f, 1.0f, 1.0f, 0.0f);
	C(glTexCoord3f, 0.0f, span, r); C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
}

static void volume_check(const char *what, float span, float r, uint32 want, int tolerance = 3)
{
	clear(0, 0, 0);
	quad_str(span, r);
	gl12_expect(what, 32, 32, want, tolerance);
}

static void texture3d_tests()
{
	printf("\n3D textures\n");
	reset_state();
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	C(glBindTexture, GL12_TEXTURE_3D, ReadMacInt32(name));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glEnable, GL12_TEXTURE_3D);
	expect_value("glEnable(GL_TEXTURE_3D)", C(glGetError), 0);
	volume_level(0, 4, 4, 4, gl12_slices);
	expect_value("glTexImage3D", C(glGetError), 0);

	// The default filter wants mipmaps, and there is one level: not drawn (3.8.10)
	C(glColor4f, 0.0f, 1.0f, 1.0f, 1.0f);
	volume_check("one level, a mipmap filter: not textured", 1, 0.125f, 0x00ffff);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	volume_check("r 0.125: the first image", 1, 0.125f, 0xff0000);
	volume_check("r 0.375: the second", 1, 0.375f, 0x00ff00);
	volume_check("r 0.625: the third", 1, 0.625f, 0x0000ff);
	volume_check("r 0.875: the fourth", 1, 0.875f, 0xffffff);
	volume_check("GL_REPEAT in r: 1.375 is the second", 1, 1.375f, 0x00ff00);

	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	volume_check("GL_LINEAR between the first two", 1, 0.25f, 0x808000);
	volume_check("GL_LINEAR, GL_REPEAT: last and first at 0", 1, 0.0f, 0xff8080);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_WRAP_R, GL12_CLAMP_TO_EDGE);
	volume_check("GL_CLAMP_TO_EDGE in r: the first at 0", 1, 0.0f, 0xff0000);
	volume_check("...and the last beyond 1", 1, 1.5f, 0xffffff);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_WRAP_R, GL12_REPEAT);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	// r across a quad, straight and in perspective (w from 1 to 3: see test_gl12_3d.inc)
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	C(glTexCoord3f, 0.0f, 0.0f, 0.0f); C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glTexCoord3f, 1.0f, 0.0f, 1.0f); C(glVertex3f, 1.0f, -1.0f, 0.0f);
	C(glTexCoord3f, 1.0f, 1.0f, 1.0f); C(glVertex3f, 1.0f, 1.0f, 0.0f);
	C(glTexCoord3f, 0.0f, 1.0f, 0.0f); C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
	gl12_expect("r across a quad: the first image", 8, 32, 0xff0000);
	gl12_expect("...the second", 24, 32, 0x00ff00);
	gl12_expect("...the third", 40, 32, 0x0000ff);
	gl12_expect("...the fourth", 56, 32, 0xffffff);
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	C(glTexCoord3f, 0.0f, 0.0f, 0.0f); C(glVertex4f, -1.0f, -1.0f, 0.0f, 1.0f);
	C(glTexCoord3f, 1.0f, 0.0f, 1.0f); C(glVertex4f, 3.0f, -3.0f, 0.0f, 3.0f);
	C(glTexCoord3f, 1.0f, 1.0f, 1.0f); C(glVertex4f, 3.0f, 3.0f, 0.0f, 3.0f);
	C(glTexCoord3f, 0.0f, 1.0f, 0.0f); C(glVertex4f, -1.0f, 1.0f, 0.0f, 1.0f);
	C(glEnd);
	gl12_expect("r in perspective: the first a quarter along", 16, 32, 0xff0000);
	gl12_expect("...the third at seven eighths", 56, 32, 0x0000ff);

	// q divides r, and the texture matrix moves it
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	C(glTexCoord4f, 0.0f, 0.0f, 0.75f, 2.0f); C(glVertex3f, -1.0f, -1.0f, 0.0f);
	C(glTexCoord4f, 2.0f, 0.0f, 0.75f, 2.0f); C(glVertex3f, 1.0f, -1.0f, 0.0f);
	C(glTexCoord4f, 2.0f, 2.0f, 0.75f, 2.0f); C(glVertex3f, 1.0f, 1.0f, 0.0f);
	C(glTexCoord4f, 0.0f, 2.0f, 0.75f, 2.0f); C(glVertex3f, -1.0f, 1.0f, 0.0f);
	C(glEnd);
	gl12_expect("q divides r", 32, 32, 0x00ff00);
	C(glMatrixMode, GL_TEXTURE);
	C(glTranslatef, 0.0f, 0.0f, 0.5f);
	volume_check("the texture matrix moves r", 1, 0.125f, 0x0000ff);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);

	// glTexSubImage3D of a texture that has been drawn
	{
		const uint32 data = alloc(4 * 4 * 4);
		for (int i = 0; i < 16; i++)
			WriteMacInt32(data + 4 * i, 0xff00ffff);
		C(glTexSubImage3D, GL12_TEXTURE_3D, 0, 0, 0, 1, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, data);
		volume_check("glTexSubImage3D", 1, 0.375f, 0xff00ff);
		volume_check("...leaves the next image", 1, 0.625f, 0x0000ff);
	}

	// glCopyTexSubImage3D: the picture, yellow, into the third image
	clear(1, 1, 0);
	C(glCopyTexSubImage3D, GL12_TEXTURE_3D, 0, 0, 0, 2, 10, 10, 4, 4);
	expect_value("glCopyTexSubImage3D", C(glGetError), 0);
	volume_check("...draws what was copied", 1, 0.625f, 0xffff00);

	// Mipmaps: red, green and blue levels. The window is 64 pixels, the base
	// level 4 texels: a span of 16 is one texel a pixel (level 0), 32 two
	// (level 1), 64 four (level 2).
	volume_level(0, 4, 4, 4, gl12_red);
	volume_level(1, 2, 2, 2, gl12_green);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	C(glColor4f, 0.0f, 1.0f, 1.0f, 1.0f);
	volume_check("two levels of three: not textured", 16, 0.5f, 0x00ffff);
	volume_level(2, 1, 1, 1, gl12_blue);
	volume_check("mipmaps: level 0 at one texel a pixel", 12, 0.5f, 0xff0000);
	volume_check("...level 1 at two", 32, 0.5f, 0x00ff00);
	volume_check("...level 2 at four", 64, 0.5f, 0x0000ff);
	volume_check("...level 0 magnified", 1, 0.5f, 0xff0000);
	// Between levels: 24 is 1.5 texels a pixel, a level of detail of 0.585
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL12_LINEAR_MIPMAP_LINEAR);
	volume_check("GL_LINEAR_MIPMAP_LINEAR between levels 0 and 1", 24, 0.5f, 0x6a9500, 12);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);

	// The level-of-detail clamps and the base and greatest levels (3.8.3, 3.8.5)
	C(glTexParameterf, GL12_TEXTURE_3D, GL12_TEXTURE_MAX_LOD, 0.0f);
	volume_check("GL_TEXTURE_MAX_LOD 0: level 0 at four texels a pixel", 64, 0.5f, 0xff0000);
	C(glTexParameterf, GL12_TEXTURE_3D, GL12_TEXTURE_MAX_LOD, 1000.0f);
	C(glTexParameterf, GL12_TEXTURE_3D, GL12_TEXTURE_MIN_LOD, 2.0f);
	volume_check("GL_TEXTURE_MIN_LOD 2: level 2 at one texel a pixel", 12, 0.5f, 0x0000ff);
	C(glTexParameterf, GL12_TEXTURE_3D, GL12_TEXTURE_MIN_LOD, -1000.0f);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_MAX_LEVEL, 1);
	volume_check("GL_TEXTURE_MAX_LEVEL 1: level 1 at four texels a pixel", 64, 0.5f, 0x00ff00);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_MAX_LEVEL, 1000);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_BASE_LEVEL, 1);
	volume_check("GL_TEXTURE_BASE_LEVEL 1: level 1 magnified", 1, 0.5f, 0x00ff00);
	volume_check("...and level 2 at two of its texels a pixel", 64, 0.5f, 0x0000ff);
	C(glTexParameteri, GL12_TEXTURE_3D, GL12_TEXTURE_BASE_LEVEL, 0);
	volume_check("GL_TEXTURE_BASE_LEVEL 0 again", 1, 0.5f, 0xff0000);

	// Both units with 3D textures: grey from unit 0 times an image of unit 1
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	volume_level(0, 1, 1, 2, [](int, int, int z) -> uint32 { return z ? 0x808080ffu : 0xffffffffu; });
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	const uint32 second = alloc(4);
	C(glGenTextures, 1, second);
	C(glBindTexture, GL12_TEXTURE_3D, ReadMacInt32(second));
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL12_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	volume_level(0, 1, 1, 4, gl12_slices);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glEnable, GL12_TEXTURE_3D);
	static const float xy[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB, 0.0f, 0.0f, 0.75f);
		C(glMultiTexCoord3fARB, GL_TEXTURE1_ARB, 0.0f, 0.0f, 0.375f);
		C(glVertex3f, xy[i][0], xy[i][1], 0.0f);
	}
	C(glEnd);
	gl12_expect("both units with 3D textures", 32, 32, 0x008000);
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB, 0.0f, 0.0f, 0.25f);
		C(glMultiTexCoord4fARB, GL_TEXTURE1_ARB, 0.0f, 0.0f, 1.25f, 2.0f);
		C(glVertex3f, xy[i][0], xy[i][1], 0.0f);
	}
	C(glEnd);
	gl12_expect("unit 1's q divides its r", 32, 32, 0x0000ff);
	// A 2D texture on unit 0 with the 3D one on unit 1
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	C(glDisable, GL12_TEXTURE_3D);
	const uint32 flat = texture(1, 1, {{0xffff00ff}});
	C(glEnable, GL_TEXTURE_2D);
	clear(0, 0, 0);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 4; i++) {
		C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB, 0.0f, 0.0f, 0.0f);
		C(glMultiTexCoord3fARB, GL_TEXTURE1_ARB, 0.0f, 0.0f, 0.375f);
		C(glVertex3f, xy[i][0], xy[i][1], 0.0f);
	}
	C(glEnd);
	gl12_expect("a 2D texture, then a 3D one: yellow times green", 32, 32, 0x00ff00);
	C(glDisable, GL_TEXTURE_2D);
	C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glDisable, GL12_TEXTURE_3D);
	C(glActiveTextureARB, GL_TEXTURE0_ARB);
	(void)flat;

	// Luminance: GL_MODULATE scales the colour
	C(glEnable, GL12_TEXTURE_3D);
	{
		const uint32 data = put_bytes({128, 255});
		C(glTexImage3D, GL12_TEXTURE_3D, 0, GL12_LUMINANCE, 1, 1, 2, 0, GL12_LUMINANCE, GL_UNSIGNED_BYTE, data);
	}
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glColor4f, 1.0f, 0.5f, 0.0f, 1.0f);
	volume_check("GL_MODULATE with a luminance 3D texture", 1, 0.25f, 0x804000);
	C(glDisable, GL12_TEXTURE_3D);
	C(glBindTexture, GL12_TEXTURE_3D, 0);
	expect_value("no error from the 3D texture tests", C(glGetError), 0);
	reset_state();
}

// Compressed textures (ARB_texture_compression, EXT_texture_compression_s3tc):
// the GPU draws the blocks decoded
static void compressed_tests()
{
	printf("\nCompressed textures\n");
	reset_state();
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	// 8 by 4 texels of DXT1: a red block, then one of blue and white columns
	const uint32 blocks = put_bytes({0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0,  0x1f, 0x00, 0xff, 0xff, 0x50, 0x50, 0x50, 0x50});
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, 0x83f0, 8, 4, 0, 16, blocks);
	expect_value("glCompressedTexImage2DARB with DXT1", C(glGetError), 0);
	C(glEnable, GL_TEXTURE_2D);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("a DXT1 block of one colour", 16, 32, 0xff0000);
	gl12_expect("...and one of two: blue", 36, 32, 0x0000ff);
	gl12_expect("...and white", 60, 32, 0xffffff);
	// glTexImage2D compresses into DXT5; its alpha blends
	const uint32 data = alloc(64);
	for (int i = 0; i < 16; i++)
		WriteMacInt32(data + 4 * i, 0xffffff80);
	C(glTexImage2D, GL_TEXTURE_2D, 0, 0x83f3, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("glTexImage2D into DXT5: its alpha blends", 32, 32, 0x808080);
	expect_value("no error from the compressed texture tests", C(glGetError), 0);
	reset_state();
}

// The colour sum (OpenGL 1.2.1, 3.9; EXT_secondary_color) and lighting's
// separate specular colour (2.13.1)
static void secondary_tests()
{
	printf("\nThe secondary colour\n");
	reset_state();
	const uint32 COLOR_SUM = 0x8458, COLOR_CONTROL = 0x81f8, SEPARATE = 0x81fa, SINGLE = 0x81f9;
	clear(0, 0, 0);
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.4, 0.0, 0.0);
	quad(-1, -1, 1, 1);
	gl12_expect("no colour sum: the colour alone", 32, 32, 0x333333);
	C(glEnable, COLOR_SUM);
	quad(-1, -1, 1, 1);
	gl12_expect("the colour sum", 32, 32, 0x993333);

	// After a texture of grey, which dims the colour alone
	const uint32 name = alloc(4), data = alloc(16);
	for (int i = 0; i < 4; i++)
		WriteMacInt32(data + 4 * i, 0x808080ff);
	C(glGenTextures, 1, name);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glEnable, GL_TEXTURE_2D);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glSecondaryColor3fEXT, 0.0, 0.25, 0.0);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("the sum comes after the texture", 32, 32, 0x80c080);

	// Fog after the sum, and the sum's clamp before the fog
	C(glEnable, GL_FOG);
	C(glFogi, GL_FOG_MODE, GL_LINEAR);
	C(glFogf, GL_FOG_START, 0.0);
	C(glFogf, GL_FOG_END, 2.0);
	C(glFogfv, GL_FOG_COLOR, put_floats({0, 0, 1, 1}));
	C(glMatrixMode, GL_MODELVIEW);
	C(glLoadIdentity);
	C(glTranslatef, 0.0, 0.0, -1.0);
	C(glSecondaryColor3fEXT, 0.8, 0.25, 0.0);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("textured, summed to 1 at most, then fogged", 32, 32, 0x8060c0);
	C(glDisable, GL_TEXTURE_2D);
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.4, 0.0, 0.0);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("no texture: summed, then fogged", 32, 32, 0x4d1a99);
	C(glDisable, GL_FOG);
	C(glLoadIdentity);
	C(glDisable, COLOR_SUM);

	// Lit: the highlight (red) apart from the glow (green), which the texture dims
	C(glEnable, GL_LIGHTING);
	C(glEnable, GL_LIGHT0);
	C(glLightModelfv, GL_LIGHT_MODEL_AMBIENT, put_floats({0, 0, 0, 1}));
	C(glLightfv, GL_LIGHT0, GL_POSITION, put_floats({0, 0, 1, 0}));
	C(glLightfv, GL_LIGHT0, GL12_DIFFUSE, put_floats({0, 0, 0, 1}));
	C(glLightfv, GL_LIGHT0, GL12_SPECULAR, put_floats({1, 1, 1, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_AMBIENT, put_floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_DIFFUSE, put_floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_SPECULAR, put_floats({1, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_EMISSION, put_floats({0, 0.5f, 0, 1}));
	C(glMaterialf, GL_FRONT_AND_BACK, GL12_SHININESS, 1.0);
	C(glNormal3f, 0.0, 0.0, 1.0);
	C(glEnable, GL_TEXTURE_2D);
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect("lit, one colour: the highlight dimmed", 32, 32, 0x804000);
	C(glLightModeli, COLOR_CONTROL, SEPARATE);
	quad(-1, -1, 1, 1);
	gl12_expect("lit, the highlight apart: not dimmed", 32, 32, 0xff4000);
	C(glLightModeli, COLOR_CONTROL, SINGLE);
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_EMISSION, put_floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_SPECULAR, put_floats({0, 0, 0, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_AMBIENT, put_floats({0.2f, 0.2f, 0.2f, 1}));
	C(glMaterialfv, GL_FRONT_AND_BACK, GL12_DIFFUSE, put_floats({0.8f, 0.8f, 0.8f, 1}));
	C(glLightModelfv, GL_LIGHT_MODEL_AMBIENT, put_floats({0.2f, 0.2f, 0.2f, 1}));
	C(glLightfv, GL_LIGHT0, GL12_DIFFUSE, put_floats({1, 1, 1, 1}));
	C(glMaterialf, GL_FRONT_AND_BACK, GL12_SHININESS, 0.0);
	C(glDisable, GL_LIGHT0);
	C(glDisable, GL_LIGHTING);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 0.0);
	expect_value("no error from the secondary colour tests", C(glGetError), 0);
	reset_state();
}

// A 2D texture's levels (OpenGL 1.2.1, 3.8.3 and 3.8.5): the base level,
// the last level and the range of the level of detail, on a GPU that works
// the level of detail out
static void level_colour(int level, int size, uint32 rgba)
{
	const uint32 data = alloc(4 * size * size);
	for (int i = 0; i < size * size; i++)
		WriteMacInt32(data + 4 * i, rgba);
	C(glTexImage2D, GL_TEXTURE_2D, level, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
}

static void level_check(const char *what, uint32 want)
{
	clear(0, 0, 0);
	quad(-1, -1, 1, 1);
	gl12_expect(what, 30, 30, want);
}

static void levels_tests()
{
	printf("\nTexture levels\n");
	reset_state();
	const uint32 name = alloc(4);
	C(glGenTextures, 1, name);
	C(glBindTexture, GL_TEXTURE_2D, ReadMacInt32(name));
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, 0x2700);		// GL_NEAREST_MIPMAP_NEAREST
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	level_colour(0, 8, 0xff0000ff);
	level_colour(1, 4, 0x00ff00ff);
	level_colour(2, 2, 0x0000ffff);
	level_colour(3, 1, 0xffffffff);
	C(glEnable, GL_TEXTURE_2D);
	// 8 texels over 64 pixels: magnified
	level_check("magnified: level 0", 0xff0000);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_BASE_LEVEL, 1);
	level_check("...base level 1: level 1", 0x00ff00);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	level_check("...with no mipmap filter too", 0x00ff00);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_BASE_LEVEL, 3);
	level_check("...base level 3", 0xffffff);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_BASE_LEVEL, 4);
	level_check("...base level 4, which has no image: no texture", 0xffffff);
	C(glColor3f, 0.0, 1.0, 1.0);
	level_check("...(the colour shows)", 0x00ffff);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_BASE_LEVEL, 0);
	C(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, 0x2700);
	// 32 times over: 4 texels of level 0 to a pixel, a level of detail of 2
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadIdentity);
	C(glScalef, 32.0, 32.0, 1.0);
	level_check("minified four times: level 2", 0x0000ff);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LEVEL, 1);
	level_check("...GL_TEXTURE_MAX_LEVEL 1: level 1", 0x00ff00);
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LEVEL, 1000);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LOD, 0.0);
	level_check("...GL_TEXTURE_MAX_LOD 0: level 0", 0xff0000);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LOD, 1000.0);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MIN_LOD, 3.0);
	level_check("...GL_TEXTURE_MIN_LOD 3: level 3", 0xffffff);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MIN_LOD, -1000.0);
	// From base level 1 the same pixels are minified twice: level 1 + 1
	C(glTexParameteri, GL_TEXTURE_2D, GL12_TEXTURE_BASE_LEVEL, 1);
	level_check("...base level 1: still level 2", 0x0000ff);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LOD, 0.0);
	level_check("...and GL_TEXTURE_MAX_LOD 0 from there: level 1", 0x00ff00);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MAX_LOD, 1000.0);
	C(glTexParameterf, GL_TEXTURE_2D, GL12_TEXTURE_MIN_LOD, 2.0);
	level_check("...and GL_TEXTURE_MIN_LOD 2 from there: level 3", 0xffffff);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	expect_value("no error from the level tests", C(glGetError), 0);
	C(glDeleteTextures, 1, name);
	reset_state();
}

static void gl12_tests(uint32 ctx)
{
	Port port = make_port(240, 120, 64, 64);
	expect_value("1.2: aglSetCurrentContext", C(aglSetCurrentContext, ctx), 1);
	expect_value("1.2: aglSetDrawable", C(aglSetDrawable, ctx, port.port), 1);
	texture3d_tests();
	compressed_tests();
	secondary_tests();
	levels_tests();
}
