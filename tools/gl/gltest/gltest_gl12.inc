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
	GL12_COMBINE = 0x8570, GL12_COMBINE_RGB = 0x8571, GL12_SUBTRACT = 0x84e7, GL12_SOURCE0_RGB = 0x8580,
	GL12_PRIMARY_COLOR = 0x8577, GL12_PREVIOUS = 0x8578,
	GL12_AMBIENT = 0x1200, GL12_DIFFUSE = 0x1201, GL12_SPECULAR = 0x1202, GL12_EMISSION = 0x1600, GL12_SHININESS = 0x1601
};

static bool verbose_lod = getenv("GLTEST_LOD_VERBOSE") != NULL;		// Every case of lod_tests(), not only those that fail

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

// --- The base level, the filters and the borders, against a reference ---
//
// OpenGL 1.2.1, 3.8.3 to 3.8.8, worked out here texel by texel for 1D, 2D
// and 3D textures and compared with every pixel drawn: the level of detail
// and the choice between the magnifying and the minifying filter are
// counted from GL_TEXTURE_BASE_LEVEL's level, the levels after it follow,
// and GL_CLAMP under a linear filter reaches the border, its colour or the
// image's own border texels.

struct LodCase {
	int dims;				// 1, 2 or 3
	int w, h, d;			// Level 0, inside the border
	int base;				// GL_TEXTURE_BASE_LEVEL
	bool texels;			// Images given with a border of texels
	uint32 wrap;			// Of every axis
	uint32 min_filter, mag_filter;
	int size;				// The square drawn, in pixels: s and t go from -0.5 to 1.5 over it
	float r0, r1;			// r at the left and at the right
};

static const float lod_border[4] = {0.2f, 0.9f, 0.4f, 1};

// A texel of the test texture: level, and place counted from inside the border (-1 and the size are the border's)
static void lod_texel(int level, int i, int j, int k, uint8 *rgba)
{
	uint32 h = (uint32)(level * 7919 + (i + 2) * 104729 + (j + 2) * 1299709 + (k + 2) * 15485863);
	h ^= h >> 13; h *= 0x5bd1e995; h ^= h >> 15;
	rgba[0] = (uint8)h; rgba[1] = (uint8)(h >> 8); rgba[2] = (uint8)(h >> 16); rgba[3] = 255;
}

static void lod_sizes(const LodCase &c, int level, int *n)
{
	n[0] = std::max(c.w >> level, 1);
	n[1] = c.dims >= 2 ? std::max(c.h >> level, 1) : 1;
	n[2] = c.dims == 3 ? std::max(c.d >> level, 1) : 1;
}

static void lod_fetch(const LodCase &c, int level, const int *at, double *out)
{
	int n[3], p[3];
	lod_sizes(c, level, n);
	bool outside = false;
	for (int k = 0; k < 3; k++) {
		p[k] = at[k];
		if (k >= c.dims)
			p[k] = 0;
		else if (c.wrap == GL_REPEAT)
			p[k] = ((p[k] % n[k]) + n[k]) % n[k];
		else if (c.wrap == GL12_CLAMP_TO_EDGE)
			p[k] = std::min(std::max(p[k], 0), n[k] - 1);
		else {
			p[k] = std::min(std::max(p[k], -1), n[k]);
			outside = outside || p[k] < 0 || p[k] >= n[k];
		}
	}
	if (outside && !c.texels) {
		for (int k = 0; k < 4; k++)
			out[k] = lod_border[k];
		return;
	}
	uint8 t[4];
	lod_texel(level, p[0], p[1], p[2], t);
	for (int k = 0; k < 4; k++)
		out[k] = t[k] / 255.0;
}

static void lod_level(const LodCase &c, int level, bool linear, const double *str, double *out)
{
	int n[3], p[3];
	double u[3], part[3];
	lod_sizes(c, level, n);
	for (int k = 0; k < 3; k++) {
		const double x = c.wrap != GL_REPEAT ? std::min(std::max(str[k], 0.0), 1.0) : str[k];
		u[k] = x * n[k];
	}
	if (!linear) {
		for (int k = 0; k < 3; k++) {
			p[k] = (int)floor(u[k]);
			if (c.wrap != GL_REPEAT)
				p[k] = std::min(p[k], n[k] - 1);
		}
		lod_fetch(c, level, p, out);
		return;
	}
	for (int k = 0; k < 3; k++) {
		p[k] = (int)floor(u[k] - 0.5);
		part[k] = k < c.dims ? u[k] - 0.5 - p[k] : 0;
	}
	for (int k = 0; k < 4; k++)
		out[k] = 0;
	for (int corner = 0; corner < 8; corner++) {
		const int q[3] = {p[0] + (corner & 1), p[1] + ((corner >> 1) & 1), p[2] + (corner >> 2)};
		double weight = 1, texel[4];
		for (int k = 0; k < 3; k++)
			weight *= (corner >> k) & 1 ? part[k] : 1 - part[k];
		if (weight == 0)
			continue;
		lod_fetch(c, level, q, texel);
		for (int k = 0; k < 4; k++)
			out[k] += weight * texel[k];
	}
}

// The level of detail of the case's pixels (3.8.5): how many texels of the
// base level a pixel is, across and up. 'low' and 'high' are the least and
// the greatest an implementation may make of it where r changes across the
// pixel along with s: 3.8.5 gives the length of (du/dx, dw/dx) as the
// ideal, and allows any scale factor from the greatest of the parts to
// their sum. Where one coordinate changes along each axis, all three are
// the same.
static double lod_lambda(const LodCase &c, double *low, double *high)
{
	int n[3];
	lod_sizes(c, c.base, n);
	const double s = 2.0 / c.size * n[0], r = c.dims == 3 ? fabs(c.r1 - c.r0) / c.size * n[2] : 0;
	const double up = c.dims >= 2 ? 2.0 / c.size * n[1] : 0;
	*low = log2(std::max(std::max(s, r), up));
	*high = log2(std::max(s + r, up));
	return log2(std::max(sqrt(s * s + r * r), up));
}

// The texture's colour at (s, t, r) of a pixel whose level of detail is lambda, as r, g, b from 0 to 255
static void lod_reference(const LodCase &c, const double *str, double lambda, double *rgb)
{
	int n[3];
	lod_sizes(c, c.base, n);
	const bool mag_linear = c.mag_filter == GL_LINEAR;
	const bool min_linear = c.min_filter == GL_LINEAR || c.min_filter == GL_LINEAR_MIPMAP_NEAREST || c.min_filter == GL12_LINEAR_MIPMAP_LINEAR;
	const bool mip_nearest = c.min_filter == GL_LINEAR_MIPMAP_NEAREST || c.min_filter == GL_NEAREST_MIPMAP_NEAREST;
	const bool mip_linear = c.min_filter == GL12_LINEAR_MIPMAP_LINEAR || c.min_filter == GL12_NEAREST_MIPMAP_LINEAR;
	int top = 0;		// The last level, counted from the base level
	while (std::max(std::max(n[0], n[1]), n[2]) >> (top + 1) > 0)
		top++;
	double out[4];
	if (lambda <= (mag_linear && !min_linear && (mip_nearest || mip_linear) ? 0.5 : 0.0))
		lod_level(c, c.base, mag_linear, str, out);
	else if (mip_nearest)
		lod_level(c, c.base + (lambda <= 0.5 ? 0 : std::min((int)ceil(lambda + 0.5) - 1, top)), min_linear, str, out);
	else if (mip_linear) {
		const int d1 = std::min((int)floor(lambda), top), d2 = std::min(d1 + 1, top);
		double one[4], two[4];
		lod_level(c, c.base + d1, min_linear, str, one);
		lod_level(c, c.base + d2, min_linear, str, two);
		const double f = lambda - floor(lambda);
		for (int k = 0; k < 4; k++)
			out[k] = one[k] * (1 - f) + two[k] * f;
	} else
		lod_level(c, c.base, min_linear, str, out);
	for (int k = 0; k < 3; k++)
		rgb[k] = out[k] * 255;
}

// How far the colour drawn is from what the case may draw at (s, t, r), in
// 255ths, and the nearest colour it may draw. With one level of detail
// allowed, that is the reference's colour. With a range of them, a filter
// that takes one level may draw the colour of any level of detail in the
// range, and one that mixes two levels a colour between those of the
// range, channel by channel.
static int lod_distance(const LodCase &c, const double *str, uint32 got, uint32 *want)
{
	double low, high;
	const double ideal = lod_lambda(c, &low, &high);
	const bool mixes = c.min_filter == GL12_NEAREST_MIPMAP_LINEAR || c.min_filter == GL12_LINEAR_MIPMAP_LINEAR;
	const int steps = high - low < 1e-9 ? 0 : 32;
	const double g[3] = {(double)((got >> 16) & 255), (double)((got >> 8) & 255), (double)(got & 255)};
	double least[3] = {255, 255, 255}, most[3] = {0, 0, 0}, best = 1e9, best_rgb[3] = {0, 0, 0};
	for (int i = 0; i <= steps; i++) {
		double rgb[3], far = 0;
		lod_reference(c, str, steps ? low + (high - low) * i / steps : ideal, rgb);
		for (int k = 0; k < 3; k++) {
			least[k] = std::min(least[k], rgb[k]);
			most[k] = std::max(most[k], rgb[k]);
			far = std::max(far, fabs(rgb[k] - g[k]));
		}
		if (far < best) {
			best = far;
			memcpy(best_rgb, rgb, sizeof(rgb));
		}
	}
	if (mixes && steps) {
		best = 0;
		for (int k = 0; k < 3; k++) {
			best_rgb[k] = std::min(std::max(g[k], least[k]), most[k]);
			best = std::max(best, fabs(best_rgb[k] - g[k]));
		}
	}
	*want = (uint32)(best_rgb[0] + 0.5) << 16 | (uint32)(best_rgb[1] + 0.5) << 8 | (uint32)(best_rgb[2] + 0.5);
	return (int)(best + 0.5);
}

// s and t are moved by this much, so that no pixel's centre lies on the line between two texels of a level
static const float lod_shift = 0.0137f;

// Whether a nearest filter of the case could take either of two texels at
// (s, t, r): within 1/64 of a texel of the line between them, on some level
static bool lod_on_a_line(const LodCase &c, const double *str)
{
	if (c.mag_filter == GL_LINEAR && (c.min_filter == GL_LINEAR || c.min_filter == GL_LINEAR_MIPMAP_NEAREST
			|| c.min_filter == GL12_LINEAR_MIPMAP_LINEAR))
		return false;
	for (int level = c.base; ; level++) {
		int n[3];
		lod_sizes(c, level, n);
		for (int k = 0; k < c.dims; k++) {
			const double u = str[k] * n[k];
			if (fabs(u - floor(u + 0.5)) < 1.0 / 64)
				return true;
		}
		if (n[0] == 1 && n[1] == 1 && n[2] == 1)
			return false;
	}
}

// Gives the case's texture every level from 0, sets its parameters, draws
// it and checks every pixel. With unit1 the texture is the second unit's,
// and the first has none.
// With 'combine' the unit is a combiner (EXT_texture_env_combine) that
// leaves white minus the texel, and the picture is turned back before it
// is compared: the same texels must come through the shader that draws
// combiners, which is another one (gpu_sdl.cpp's fragment_for()).
static void lod_check(const char *what, const LodCase &c, int tolerance = 2, bool unit1 = false, bool combine = false)
{
	const uint32 ram_mark = ram_next;
	const uint32 target = c.dims == 1 ? GL_TEXTURE_1D : c.dims == 2 ? GL_TEXTURE_2D : GL12_TEXTURE_3D;
	const uint32 name = alloc(4);
	if (unit1)
		C(glActiveTextureARB, GL_TEXTURE1_ARB);
	C(glGenTextures, 1, name);
	C(glBindTexture, target, ReadMacInt32(name));
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const int b = c.texels ? 1 : 0;
	for (int level = 0; ; level++) {
		int n[3];
		lod_sizes(c, level, n);
		const int iw = n[0] + 2 * b, ih = c.dims >= 2 ? n[1] + 2 * b : 1, id = c.dims == 3 ? n[2] + 2 * b : 1;
		const uint32 data = alloc(4 * iw * ih * id);
		for (int k = 0; k < id; k++)
			for (int j = 0; j < ih; j++)
				for (int i = 0; i < iw; i++) {
					uint8 t[4];
					lod_texel(level, i - b, c.dims >= 2 ? j - b : 0, c.dims == 3 ? k - b : 0, t);
					for (int q = 0; q < 4; q++)
						WriteMacInt8(data + 4 * ((k * ih + j) * iw + i) + q, t[q]);
				}
		if (c.dims == 1)
			C(glTexImage1D, GL_TEXTURE_1D, level, GL_RGBA, iw, b, GL_RGBA, GL_UNSIGNED_BYTE, data);
		else if (c.dims == 2)
			C(glTexImage2D, GL_TEXTURE_2D, level, GL_RGBA, iw, ih, b, GL_RGBA, GL_UNSIGNED_BYTE, data);
		else
			C(glTexImage3D, GL12_TEXTURE_3D, level, GL_RGBA, iw, ih, id, b, GL_RGBA, GL_UNSIGNED_BYTE, data);
		if (n[0] == 1 && n[1] == 1 && n[2] == 1)
			break;
	}
	C(glTexParameteri, target, GL12_TEXTURE_BASE_LEVEL, c.base);
	C(glTexParameteri, target, GL_TEXTURE_MIN_FILTER, c.min_filter);
	C(glTexParameteri, target, GL_TEXTURE_MAG_FILTER, c.mag_filter);
	C(glTexParameteri, target, GL_TEXTURE_WRAP_S, c.wrap);
	C(glTexParameteri, target, GL_TEXTURE_WRAP_T, c.wrap);
	if (c.dims == 3)
		C(glTexParameteri, target, GL12_TEXTURE_WRAP_R, c.wrap);
	C(glTexParameterfv, target, GL_TEXTURE_BORDER_COLOR, put_floats({lod_border[0], lod_border[1], lod_border[2], lod_border[3]}));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, combine ? GL12_COMBINE : GL_REPLACE);
	if (combine) {
		C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_COMBINE_RGB, GL12_SUBTRACT);
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_SOURCE0_RGB, GL12_PRIMARY_COLOR);
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_SOURCE0_RGB + 1, GL_TEXTURE);
	}
	C(glEnable, target);
	clear(0, 0, 0);
	const float size = (float)c.size;
	C(glBegin, GL_QUADS);
	const float low = -0.5f + lod_shift, high = 1.5f + lod_shift;
	const uint32 unit = unit1 ? GL_TEXTURE1_ARB : GL_TEXTURE0_ARB;
	C(glMultiTexCoord3fARB, unit, low, low, c.r0); C(glVertex3f, 0.0, 0.0, 0.0);
	C(glMultiTexCoord3fARB, unit, high, low, c.r1); C(glVertex3f, size, 0.0, 0.0);
	C(glMultiTexCoord3fARB, unit, high, high, c.r1); C(glVertex3f, size, size, 0.0);
	C(glMultiTexCoord3fARB, unit, low, high, c.r0); C(glVertex3f, 0.0, size, 0.0);
	C(glEnd);
	const uint32 got_error = C(glGetError);
	const uint32 buf = alloc(4 * c.size * c.size);
	C(glReadPixels, 0, 0, c.size, c.size, GL_RGBA, GL_UNSIGNED_BYTE, buf);
	C(glDisable, target);
	C(glDeleteTextures, 1, name);
	if (combine) {
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_COMBINE_RGB, GL_MODULATE);
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_SOURCE0_RGB, GL_TEXTURE);
		C(glTexEnvi, GL_TEXTURE_ENV, GL12_SOURCE0_RGB + 1, GL12_PREVIOUS);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	}
	if (unit1)
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
	int worst = 0, wx = 0, wy = 0, bad = 0, compared = 0;
	uint32 wgot = 0, wwant = 0;
	for (int y = 0; y < c.size; y++)
		for (int x = 0; x < c.size; x++) {
			const uint32 at = buf + 4 * (y * c.size + x);
			uint32 got = ReadMacInt8(at) << 16 | ReadMacInt8(at + 1) << 8 | ReadMacInt8(at + 2);
			if (combine)
				got ^= 0xffffff;		// White minus the texel, back to the texel
			const double fx = (x + 0.5) / c.size;
			const double str[3] = {low + 2.0 * fx, low + 2.0 * (y + 0.5) / c.size, c.r0 + (c.r1 - c.r0) * fx};
			if (lod_on_a_line(c, str))
				continue;
			compared++;
			uint32 want;
			const int most = lod_distance(c, str, got, &want);
			if (most > tolerance)
				bad++;
			if (most > worst) {
				worst = most; wx = x; wy = y; wgot = got; wwant = want;
			}
		}
	// Most pixels are compared: a case that leaves out more than half proves little
	const bool ok = worst <= tolerance && got_error == 0 && compared * 2 > c.size * c.size;
	checks++;
	if (!ok || verbose_lod)
		printf("%s  %-62s worst %d of 255 at %d,%d (%06x, wanted %06x), %d pixels of %d off\n", ok ? "ok  " : "FAIL", what, worst, wx, wy,
			wgot, wwant, bad, compared);
	if (!ok)
		failures++;
	ram_next = ram_mark;
}

static const char *lod_filter_name(uint32 f)
{
	switch (f) {
	case GL_NEAREST: return "N";
	case GL_LINEAR: return "L";
	case GL_NEAREST_MIPMAP_NEAREST: return "NmN";
	case GL_LINEAR_MIPMAP_NEAREST: return "LmN";
	case GL12_NEAREST_MIPMAP_LINEAR: return "NmL";
	}
	return "LmL";
}

static void lod_tests()
{
	printf("\nThe base level, the filters and the borders, against a reference\n");
	reset_state();
	C(glMatrixMode, GL_PROJECTION);
	C(glOrtho, 0, 64, 0, 64, -1, 1);
	C(glMatrixMode, GL_MODELVIEW);
	const int before = failures, first = checks;
	static const uint32 min_filters[6] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
		GL12_NEAREST_MIPMAP_LINEAR, GL12_LINEAR_MIPMAP_LINEAR};
	static const uint32 mag_filters[2] = {GL_NEAREST, GL_LINEAR};
	char what[128];
	// Every pair of filters, each kind of texture, base levels 0 to 2, at
	// levels of detail of -1, 1 and 2 counted from the base level, which is
	// 16 texels wide: the square is 64, 16 and 8 pixels. GL_REPEAT, so that
	// no border comes into it.
	for (int dims = 1; dims <= 3; dims++)
		for (int base = 0; base <= 2; base++)
			for (int f = 0; f < 12; f++)
				for (int size = 64; size >= 8; size = size == 64 ? 16 : size / 2) {
					const LodCase c = {dims, 16 << base, 16 << base, 4 << base, base, false, GL_REPEAT, min_filters[f / 2],
						mag_filters[f % 2], size, 0.3f, 0.3f};
					snprintf(what, sizeof(what), "%dD base %d min %s mag %s, %d pixels", dims, base, lod_filter_name(c.min_filter),
						lod_filter_name(c.mag_filter), size);
					lod_check(what, c, 3);
				}
	// Between levels, where the texture is sampled here and not by the GPU's sampler: a base level above 0, 1D and 2D
	for (int dims = 1; dims <= 2; dims++)
		for (int f = 0; f < 12; f++)
			for (int size = 24; size >= 12; size -= 4) {
				const LodCase c = {dims, 32, 32, 1, 1, false, GL_REPEAT, min_filters[f / 2], mag_filters[f % 2], size, 0, 0};
				snprintf(what, sizeof(what), "%dD base 1 min %s mag %s, %d pixels: between levels", dims, lod_filter_name(c.min_filter),
					lod_filter_name(c.mag_filter), size);
				lod_check(what, c);
			}
	// GL_CLAMP_TO_EDGE with a base level above 0: no border, whatever the filters
	for (int dims = 1; dims <= 2; dims++)
		for (int f = 0; f < 12; f++)
			for (int size = 64; size >= 12; size = size == 64 ? 20 : size - 8) {
				const LodCase c = {dims, 32, 16, 1, 1, false, GL12_CLAMP_TO_EDGE, min_filters[f / 2], mag_filters[f % 2], size, 0, 0};
				snprintf(what, sizeof(what), "%dD base 1 GL_CLAMP_TO_EDGE min %s mag %s, %d pixels", dims, lod_filter_name(c.min_filter),
					lod_filter_name(c.mag_filter), size);
				lod_check(what, c);
			}
	// GL_CLAMP and the border with a base level above 0, 1D and 2D
	for (int dims = 1; dims <= 2; dims++)
		for (int texels = 0; texels < 2; texels++)
			for (int f = 0; f < 12; f++)
				for (int size = 64; size >= 12; size = size == 64 ? 20 : size - 8) {
					const LodCase c = {dims, 32, 16, 1, 1, texels != 0, GL_CLAMP, min_filters[f / 2], mag_filters[f % 2], size, 0, 0};
					snprintf(what, sizeof(what), "%dD base 1 GL_CLAMP%s min %s mag %s, %d pixels", dims, texels ? ", border texels" : "",
						lod_filter_name(c.min_filter), lod_filter_name(c.mag_filter), size);
					lod_check(what, c);
				}
	// 3D textures and the border (3.8.5 with three coordinates): r inside, and going from before the texture to past it
	for (int base = 0; base <= 1; base++)
		for (int texels = 0; texels < 2; texels++)
			for (int f = 0; f < 12; f++)
				for (int size = 64; size >= 12; size = size == 64 ? 20 : size - 8)
					for (int slope = 0; slope < 2; slope++) {
						const LodCase c = {3, 16 << base, 8 << base, 4 << base, base, texels != 0, GL_CLAMP, min_filters[f / 2],
							mag_filters[f % 2], size, slope ? -0.25f : 0.4f, slope ? 1.25f : 0.4f};
						snprintf(what, sizeof(what), "3D base %d GL_CLAMP%s min %s mag %s, %d pixels%s", base, texels ? ", border texels" : "",
							lod_filter_name(c.min_filter), lod_filter_name(c.mag_filter), size, slope ? ", r sloping" : "");
						lod_check(what, c);
					}
	// GL_CLAMP_TO_EDGE of a 3D texture: no border
	{
		const LodCase c = {3, 8, 8, 4, 0, true, GL12_CLAMP_TO_EDGE, GL_LINEAR, GL_LINEAR, 64, -0.25f, 1.25f};
		lod_check("3D GL_CLAMP_TO_EDGE, linear, border texels given: not sampled", c, 3);
	}
	// The second texture unit the same
	for (int f = 0; f < 12; f++)
		for (int kind = 0; kind < 5; kind++)
			for (int size = 64; size >= 12; size -= 52) {
				static const char *const kinds[5] = {"1D base 1", "2D base 1", "2D base 1 GL_CLAMP, border texels", "3D GL_CLAMP",
					"3D base 1 GL_CLAMP, border texels"};
				const LodCase all[5] = {
					{1, 32, 32, 1, 1, false, GL_REPEAT, min_filters[f / 2], mag_filters[f % 2], size, 0, 0},
					{2, 32, 16, 1, 1, false, GL_REPEAT, min_filters[f / 2], mag_filters[f % 2], size, 0, 0},
					{2, 32, 16, 1, 1, true, GL_CLAMP, min_filters[f / 2], mag_filters[f % 2], size, 0, 0},
					{3, 16, 8, 4, 0, false, GL_CLAMP, min_filters[f / 2], mag_filters[f % 2], size, -0.25f, 1.25f},
					{3, 32, 16, 8, 1, true, GL_CLAMP, min_filters[f / 2], mag_filters[f % 2], size, 0.4f, 0.4f}};
				snprintf(what, sizeof(what), "unit 1: %s min %s mag %s, %d pixels", kinds[kind], lod_filter_name(all[kind].min_filter),
					lod_filter_name(all[kind].mag_filter), size);
				lod_check(what, all[kind], 2, true);
				// And each unit as a combiner: the shader that draws those samples the same
				for (int unit = 0; unit < 2; unit++) {
					snprintf(what, sizeof(what), "combiner on unit %d: %s min %s mag %s, %d pixels", unit, kinds[kind],
						lod_filter_name(all[kind].min_filter), lod_filter_name(all[kind].mag_filter), size);
					lod_check(what, all[kind], 2, unit == 1, true);
				}
			}
	// A combiner over a 3D texture that needs no sampling by hand
	{
		const LodCase c = {3, 8, 8, 4, 0, false, GL12_CLAMP_TO_EDGE, GL_LINEAR, GL_LINEAR, 64, -0.25f, 1.25f};
		lod_check("combiner: 3D GL_CLAMP_TO_EDGE, linear", c, 3, false, true);
	}
	printf("%d of %d cases failed\n", failures - before, checks - first);
	C(glMatrixMode, GL_PROJECTION);
	C(glLoadIdentity);
	C(glMatrixMode, GL_MODELVIEW);
	reset_state();
}

static void gl12_tests(uint32 ctx)
{
	Port port = make_port(240, 120, 64, 64);
	expect_value("1.2: aglSetCurrentContext", C(aglSetCurrentContext, ctx), 1);
	expect_value("1.2: aglSetDrawable", C(aglSetDrawable, ctx, port.port), 1);
	// What a program reads: glGetString(GL_VERSION), a C string in guest memory
	{
		const uint32 at = C(glGetString, 0x1f02);
		const char *v = at ? (const char *)Mac2HostAddr(at) : "";
		const bool ok = strncmp(v, "1.2", 3) == 0 && (v[3] == 0 || v[3] == ' ' || v[3] == '.');
		checks++;
		printf("%s  glGetString(GL_VERSION) says 1.2: \"%s\"\n", ok ? "ok  " : "FAIL", v);
		if (!ok)
			failures++;
	}
	texture3d_tests();
	compressed_tests();
	secondary_tests();
	levels_tests();
	lod_tests();
}
