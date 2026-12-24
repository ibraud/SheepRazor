// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The secondary colour and the colour sum: EXT_secondary_color, and OpenGL
// 1.2.1's separate specular colour (2.13.1) and colour sum (3.9).
// Included by test_gl12.cpp.

static void get_floats(uint32 pname, float *v, int n)
{
	for (int i = 0; i < n; i++)
		put_float(scratch + 4 * i, -99);
	C(glGetFloatv, pname, scratch);
	for (int i = 0; i < n; i++)
		v[i] = get_float(scratch + 4 * i);
}

static bool secondary_is(float r, float g, float b)
{
	float v[4];
	get_floats(GL_CURRENT_SECONDARY_COLOR_EXT, v, 4);
	return fabsf(v[0] - r) < 0.005f && fabsf(v[1] - g) < 0.005f && fabsf(v[2] - b) < 0.005f && v[3] == 0;
}

static void secondary_state()
{
	check("GL_COLOR_SUM_EXT starts off", C(glIsEnabled, (uint32)GL_COLOR_SUM_EXT) == 0 && get_int(GL_COLOR_SUM_EXT) == 0);
	C(glEnable, (uint32)GL_COLOR_SUM_EXT);
	check_error("glEnable(GL_COLOR_SUM_EXT)", GL_NO_ERROR);
	check("...and it is on", C(glIsEnabled, (uint32)GL_COLOR_SUM_EXT) == 1 && get_int(GL_COLOR_SUM_EXT) == 1);
	C(glPushAttrib, 0x00002000);
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);
	check("...and off", C(glIsEnabled, (uint32)GL_COLOR_SUM_EXT) == 0);
	C(glPopAttrib);
	check("glPopAttrib(GL_ENABLE_BIT) puts it back", C(glIsEnabled, (uint32)GL_COLOR_SUM_EXT) == 1);
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);

	// The current secondary colour: (0, 0, 0, 0) at first, and its alpha stays 0
	check("the secondary colour starts as 0, 0, 0, 0", secondary_is(0, 0, 0));
	check_error("glGetFloatv(GL_CURRENT_SECONDARY_COLOR_EXT)", GL_NO_ERROR);
	C(glSecondaryColor3fEXT, 0.25, 0.5, 0.75);
	check("glSecondaryColor3fEXT", secondary_is(0.25f, 0.5f, 0.75f));
	C(glSecondaryColor3dEXT, 0.75, 0.25, 0.5);
	check("glSecondaryColor3dEXT", secondary_is(0.75f, 0.25f, 0.5f));
	C(glSecondaryColor3ubEXT, 255, 0, 51);
	check("glSecondaryColor3ubEXT", secondary_is(1, 0, 0.2f));
	C(glSecondaryColor3bEXT, 127, 0, 0);
	check("glSecondaryColor3bEXT", secondary_is(1, 0, 0));
	C(glSecondaryColor3usEXT, 0, 65535, 0);
	check("glSecondaryColor3usEXT", secondary_is(0, 1, 0));
	C(glSecondaryColor3sEXT, 0, 0, 32767);
	check("glSecondaryColor3sEXT", secondary_is(0, 0, 1));
	C(glSecondaryColor3uiEXT, 0xffffffffu, 0u, 0xffffffffu);
	check("glSecondaryColor3uiEXT", secondary_is(1, 0, 1));
	C(glSecondaryColor3iEXT, 0x7fffffff, 0x7fffffff, 0);
	check("glSecondaryColor3iEXT", secondary_is(1, 1, 0));
	C(glSecondaryColor3fvEXT, floats({0.5f, 0.25f, 0.125f}));
	check("glSecondaryColor3fvEXT", secondary_is(0.5f, 0.25f, 0.125f));
	C(glSecondaryColor3ubvEXT, bytes({51, 102, 255}));
	check("glSecondaryColor3ubvEXT", secondary_is(0.2f, 0.4f, 1));
	{
		const uint32 d = alloc(24), s = alloc(8), i = alloc(12);
		const double dv[3] = {0.125, 0.5, 1};
		for (int k = 0; k < 3; k++) {
			uint64_t u;
			memcpy(&u, &dv[k], 8);
			WriteMacInt32(d + 8 * k, (uint32)(u >> 32));
			WriteMacInt32(d + 8 * k + 4, (uint32)u);
			WriteMacInt16(s + 2 * k, k == 1 ? 0xffff : 0);
			WriteMacInt32(i + 4 * k, k == 2 ? 0x7fffffff : 0);
		}
		C(glSecondaryColor3dvEXT, d);
		check("glSecondaryColor3dvEXT", secondary_is(0.125f, 0.5f, 1));
		C(glSecondaryColor3usvEXT, s);
		check("glSecondaryColor3usvEXT", secondary_is(0, 1, 0));
		C(glSecondaryColor3ivEXT, i);
		check("glSecondaryColor3ivEXT", secondary_is(0, 0, 1));
		C(glSecondaryColor3uivEXT, i);
		check("glSecondaryColor3uivEXT", secondary_is(0, 0, 0.5f));
		WriteMacInt16(s, 0x7fff);
		C(glSecondaryColor3svEXT, s);
		check("glSecondaryColor3svEXT", secondary_is(1, 0, 0));
		C(glSecondaryColor3bvEXT, bytes({0, 127, 0}));
		check("glSecondaryColor3bvEXT", secondary_is(0, 1, 0));
	}
	check_error("the sixteen glSecondaryColor3 calls", GL_NO_ERROR);
	C(glSecondaryColor3fEXT, 0.25, 0.5, 0.75);
	C(glPushAttrib, 0x00000001);
	C(glSecondaryColor3fEXT, 1.0, 1.0, 1.0);
	C(glPopAttrib);
	check("glPopAttrib(GL_CURRENT_BIT) puts the secondary colour back", secondary_is(0.25f, 0.5f, 0.75f));
	// Between glBegin and glEnd, as glColor is
	C(glBegin, (uint32)GL_POINTS);
	C(glSecondaryColor3fEXT, 0.5, 0.5, 0.5);
	C(glEnd);
	check_error("glSecondaryColor3fEXT between glBegin and glEnd", GL_NO_ERROR);
	check("...is taken", secondary_is(0.5f, 0.5f, 0.5f));
	// In a display list
	C(glNewList, 77, 0x1300);
	C(glSecondaryColor3fEXT, 0.125, 0.25, 0.375);
	C(glEndList);
	check("a list being made leaves the secondary colour", secondary_is(0.5f, 0.5f, 0.5f));
	C(glCallList, 77);
	check("...and sets it when called", secondary_is(0.125f, 0.25f, 0.375f));
	C(glDeleteLists, 77, 1);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 0.0);

	// The array
	check("GL_SECONDARY_COLOR_ARRAY_EXT starts off", C(glIsEnabled, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT) == 0);
	check("its size starts at 3", get_int(GL_SECONDARY_COLOR_ARRAY_SIZE_EXT) == 3);
	check("its type starts as GL_FLOAT", get_int(GL_SECONDARY_COLOR_ARRAY_TYPE_EXT) == GL_FLOAT);
	check("its stride starts at 0", get_int(GL_SECONDARY_COLOR_ARRAY_STRIDE_EXT) == 0);
	check_error("the secondary colour array's values", GL_NO_ERROR);
	const uint32 mem = alloc(64);
	C(glSecondaryColorPointerEXT, 3, (uint32)GL_UNSIGNED_BYTE, 4, mem);
	check_error("glSecondaryColorPointerEXT", GL_NO_ERROR);
	check("...its type", get_int(GL_SECONDARY_COLOR_ARRAY_TYPE_EXT) == GL_UNSIGNED_BYTE);
	check("...its stride", get_int(GL_SECONDARY_COLOR_ARRAY_STRIDE_EXT) == 4);
	WriteMacInt32(scratch, 0);
	C(glGetPointerv, (uint32)GL_SECONDARY_COLOR_ARRAY_POINTER_EXT, scratch);
	check("...its pointer", ReadMacInt32(scratch) == mem);
	check_error("glGetPointerv(GL_SECONDARY_COLOR_ARRAY_POINTER_EXT)", GL_NO_ERROR);
	C(glSecondaryColorPointerEXT, 4, (uint32)GL_FLOAT, 0, mem);
	check_error("a size of 4: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glSecondaryColorPointerEXT, 3, (uint32)GL_RGB, 0, mem);
	check_error("a type that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glSecondaryColorPointerEXT, 3, (uint32)GL_FLOAT, -1, mem);
	check_error("a stride below 0: GL_INVALID_VALUE", GL_INVALID_VALUE);
	check("...and the array stays", get_int(GL_SECONDARY_COLOR_ARRAY_TYPE_EXT) == GL_UNSIGNED_BYTE);
	C(glEnableClientState, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT);
	check_error("glEnableClientState(GL_SECONDARY_COLOR_ARRAY_EXT)", GL_NO_ERROR);
	check("...and it is on", C(glIsEnabled, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT) == 1);
	C(glPushClientAttrib, 2);
	C(glDisableClientState, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT);
	C(glSecondaryColorPointerEXT, 3, (uint32)GL_FLOAT, 0, 0);
	C(glPopClientAttrib);
	check("glPopClientAttrib puts the array back", C(glIsEnabled, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT) == 1
		&& get_int(GL_SECONDARY_COLOR_ARRAY_TYPE_EXT) == GL_UNSIGNED_BYTE);
	C(glInterleavedArrays, (uint32)GL_V2F, 0, mem);
	check("glInterleavedArrays turns it off", C(glIsEnabled, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT) == 0);
	C(glDisableClientState, (uint32)GL_VERTEX_ARRAY);
	C(glSecondaryColorPointerEXT, 3, (uint32)GL_FLOAT, 0, 0);

	// The light model's colour control
	check("GL_LIGHT_MODEL_COLOR_CONTROL starts as GL_SINGLE_COLOR", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SINGLE_COLOR);
	check_error("glGet of it", GL_NO_ERROR);
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (uint32)GL_SEPARATE_SPECULAR_COLOR);
	check_error("glLightModeli(GL_LIGHT_MODEL_COLOR_CONTROL)", GL_NO_ERROR);
	check("...is taken", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SEPARATE_SPECULAR_COLOR);
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (uint32)GL_LIGHTING);
	check_error("a value that is neither: GL_INVALID_ENUM", GL_INVALID_ENUM);
	check("...and the control stays", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SEPARATE_SPECULAR_COLOR);
	C(glPushAttrib, 0x00000040);
	C(glLightModelf, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (double)GL_SINGLE_COLOR);
	check("glLightModelf", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SINGLE_COLOR);
	C(glPopAttrib);
	check("glPopAttrib(GL_LIGHTING_BIT) puts it back", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SEPARATE_SPECULAR_COLOR);
	C(glLightModelfv, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, floats({(float)GL_SINGLE_COLOR}));
	check("glLightModelfv", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SINGLE_COLOR);
	WriteMacInt32(scratch + 64, GL_SEPARATE_SPECULAR_COLOR);
	C(glLightModeliv, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, scratch + 64);
	check("glLightModeliv", get_int(GL_LIGHT_MODEL_COLOR_CONTROL) == GL_SEPARATE_SPECULAR_COLOR);
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (uint32)GL_SINGLE_COLOR);
	check_error("the light model calls", GL_NO_ERROR);
}

// A quad over the whole window at z, counter-clockwise or clockwise, with texture coordinates over it
static void quad_z(float z, bool clockwise = false)
{
	static const float xy[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
	C(glBegin, (uint32)GL_QUADS);
	for (int i = 0; i < 4; i++) {
		const float *p = xy[clockwise ? 3 - i : i];
		C(glTexCoord2f, (p[0] + 1) / 2, (p[1] + 1) / 2);
		C(glVertex3f, p[0], p[1], z);
	}
	C(glEnd);
}

static void secondary_drawing()
{
	C(glMatrixMode, (uint32)GL_PROJECTION);
	C(glLoadIdentity);
	C(glMatrixMode, (uint32)GL_MODELVIEW);
	C(glLoadIdentity);

	// 3.9: the secondary colour is added only where the sum is on
	clear();
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.4, 0.0, 0.0);
	quad_z(0);
	check_pixel("without GL_COLOR_SUM_EXT the secondary colour is not added", 32, 24, 0x333333);
	C(glEnable, (uint32)GL_COLOR_SUM_EXT);
	quad_z(0);
	check_pixel("with it, colour + secondary colour", 32, 24, 0x993333);
	C(glColor3f, 0.8, 0.8, 0.8);
	C(glSecondaryColor3fEXT, 0.6, 0.0, 0.1);
	quad_z(0);
	check_pixel("the sum stops at 1", 32, 24, 0xffcce6);

	// Flat: the provoking vertex's secondary colour (2.13.7)
	clear();
	C(glShadeModel, (uint32)GL_FLAT);
	C(glColor3f, 0.0, 0.0, 0.0);
	C(glBegin, (uint32)GL_TRIANGLES);
	C(glSecondaryColor3fEXT, 1.0, 0.0, 0.0); C(glVertex2f, -1.0, -1.0);
	C(glSecondaryColor3fEXT, 0.0, 1.0, 0.0); C(glVertex2f, 3.0, -1.0);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 1.0); C(glVertex2f, -1.0, 3.0);
	C(glEnd);
	check_pixel("flat: the last vertex's secondary colour", 8, 8, 0x0000ff);
	C(glShadeModel, (uint32)GL_SMOOTH);
	clear();
	C(glBegin, (uint32)GL_TRIANGLES);
	C(glSecondaryColor3fEXT, 1.0, 0.0, 0.0); C(glVertex2f, -1.0, -1.0);
	C(glSecondaryColor3fEXT, 0.0, 1.0, 0.0); C(glVertex2f, 3.0, -1.0);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 1.0); C(glVertex2f, -1.0, 3.0);
	C(glEnd);
	{
		const uint32 p = pixel(1, 1), q = pixel(60, 1);
		check("smooth: the secondary colour goes from vertex to vertex", (p >> 16) > 0xe0 && ((q >> 8) & 255) > 0x60 && (q >> 16) > 0x60);
	}

	// After texturing: a grey texture modulates the colour, not the secondary colour
	const uint32 name = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, name);
	nearest(GL_TEXTURE_2D);
	C(glTexImage2D, (uint32)GL_TEXTURE_2D, 0, (uint32)GL_RGBA, 2, 2, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE,
		bytes(std::vector<uint8>(16, 128)));
	C(glTexEnvi, (uint32)GL_TEXTURE_ENV, (uint32)GL_TEXTURE_ENV_MODE, (uint32)GL_MODULATE);
	C(glEnable, (uint32)GL_TEXTURE_2D);
	clear();
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glSecondaryColor3fEXT, 0.0, 0.25, 0.0);
	quad_z(0);
	check_pixel("the sum comes after the texture", 32, 24, 0x80c080);
	C(glDisable, (uint32)GL_TEXTURE_2D);

	// The array, in glDrawArrays and glArrayElement
	{
		const uint32 pos = floats({-1, -1, 1, -1, 1, 1, -1, 1});
		const uint32 sec = bytes({0, 102, 0, 0, 102, 0, 0, 102, 0, 0, 102, 0});
		C(glVertexPointer, 2, (uint32)GL_FLOAT, 0, pos);
		C(glSecondaryColorPointerEXT, 3, (uint32)GL_UNSIGNED_BYTE, 0, sec);
		C(glEnableClientState, (uint32)GL_VERTEX_ARRAY);
		C(glEnableClientState, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT);
		C(glColor3f, 0.2, 0.2, 0.2);
		C(glSecondaryColor3fEXT, 1.0, 0.0, 0.0);
		clear();
		C(glDrawArrays, (uint32)GL_QUADS, 0, 4);
		check_pixel("glDrawArrays takes the array's secondary colours", 32, 24, 0x339933);
		check("...and leaves the current one", secondary_is(1, 0, 0));
		clear();
		C(glBegin, (uint32)GL_QUADS);
		for (int i = 0; i < 4; i++)
			C(glArrayElement, i);
		C(glEnd);
		check_pixel("glArrayElement too", 32, 24, 0x339933);
		check("...and it becomes the current one", secondary_is(0, 0.4f, 0));
		// A list keeps the array's values as they were when it was made
		C(glNewList, 78, 0x1300);
		C(glDrawArrays, (uint32)GL_QUADS, 0, 4);
		C(glEndList);
		for (int i = 0; i < 12; i++)
			WriteMacInt8(sec + i, 255);
		clear();
		C(glCallList, 78);
		check_pixel("glDrawArrays in a list: the secondary colours of then", 32, 24, 0x339933);
		C(glDeleteLists, 78, 1);
		C(glDisableClientState, (uint32)GL_SECONDARY_COLOR_ARRAY_EXT);
		C(glDisableClientState, (uint32)GL_VERTEX_ARRAY);
	}

	// Fog comes after the sum (3.10), and the sum's clamp before the fog
	C(glEnable, (uint32)GL_FOG);
	C(glFogi, (uint32)GL_FOG_MODE, (uint32)GL_LINEAR);
	C(glFogf, (uint32)GL_FOG_START, 0.0);
	C(glFogf, (uint32)GL_FOG_END, 2.0);
	C(glFogfv, (uint32)GL_FOG_COLOR, floats({0, 0, 1, 1}));
	C(glMatrixMode, (uint32)GL_MODELVIEW);
	C(glTranslatef, 0.0, 0.0, -1.0);		// The eye is 1 from the quad: half fog
	clear();
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.4, 0.0, 0.0);
	quad_z(0);
	check_pixel("fog mixes the sum", 32, 24, 0x4d1a99);
	C(glColor3f, 0.8, 0.8, 0.8);
	C(glSecondaryColor3fEXT, 0.6, 0.0, 0.0);
	quad_z(0);
	check_pixel("...and a sum over 1 is 1 before the fog", 32, 24, 0x8066e6);
	C(glEnable, (uint32)GL_TEXTURE_2D);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glSecondaryColor3fEXT, 0.8, 0.25, 0.0);
	quad_z(0);
	check_pixel("...with a texture too", 32, 24, 0x8060c0);
	C(glDisable, (uint32)GL_TEXTURE_2D);
	C(glDisable, (uint32)GL_FOG);
	C(glLoadIdentity);

	// A bitmap takes the raster position's secondary colour
	clear();
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.4, 0.0, 0.0);
	C(glRasterPos2f, -0.5, -0.5);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 1.0);
	C(glPixelStorei, (uint32)GL_UNPACK_ALIGNMENT, 1);
	C(glBitmap, 8, 8, 0.0, 0.0, 0.0, 0.0, bytes(std::vector<uint8>(8, 0xff)));
	check_pixel("glBitmap: the raster colour + its secondary colour", 18, 14, 0x993333);
	// So do a picture's pixels: each is a fragment, summed after texturing (3.6.4, 3.9)
	clear();
	C(glDrawPixels, 4, 4, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, bytes(std::vector<uint8>(64, 0x33)));
	check_pixel("glDrawPixels: the picture + the raster position's secondary colour", 18, 14, 0x993333);
	// An antialiased point's vertices have the secondary colour with their coverage (gpu::Cover::more)
	clear();
	C(glEnable, 0xb10);		// GL_POINT_SMOOTH
	C(glPointSize, 9.0);
	C(glColor3f, 0.2, 0.2, 0.2);
	C(glSecondaryColor3fEXT, 0.0, 0.4, 0.0);
	C(glBegin, (uint32)GL_POINTS);
	C(glVertex2f, 0.015625, 0.0208334);		// The middle of pixel (32, 24)
	C(glEnd);
	check_pixel("an antialiased point: its colour + the secondary colour", 32, 24, 0x339933);
	check_pixel("...and nothing outside it", 40, 24, 0x000000);
	C(glDisable, 0xb10);
	C(glPointSize, 1.0);
	// The sum goes off and comes back with glPushAttrib and glPopAttrib
	// (a vertex has a secondary colour only while the sum is made)
	C(glPushAttrib, 0x2000);		// GL_ENABLE_BIT
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);
	clear();
	quad_z(0);
	check_pixel("GL_COLOR_SUM_EXT off inside glPushAttrib: no sum", 32, 24, 0x333333);
	C(glPopAttrib);
	clear();
	quad_z(0);
	check_pixel("glPopAttrib brings the sum back", 32, 24, 0x339933);
	// The raster position keeps the secondary colour of its time, sum or no sum
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 0.6);
	C(glRasterPos2f, -0.5, -0.5);
	C(glSecondaryColor3fEXT, 0.0, 0.4, 0.0);
	C(glEnable, (uint32)GL_COLOR_SUM_EXT);
	clear();
	C(glBitmap, 8, 8, 0.0, 0.0, 0.0, 0.0, bytes(std::vector<uint8>(8, 0xff)));
	check_pixel("a raster position set with the sum off has its secondary colour", 18, 14, 0x3333cc);
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);

	// 2.13.1: lighting. A light straight on with a white highlight; the
	// material shines red, glows green by itself and reflects nothing else.
	C(glEnable, (uint32)GL_LIGHTING);
	C(glEnable, (uint32)GL_LIGHT0);
	C(glLightModelfv, (uint32)GL_LIGHT_MODEL_AMBIENT, floats({0, 0, 0, 1}));
	C(glLightfv, (uint32)GL_LIGHT0, (uint32)GL_POSITION, floats({0, 0, 1, 0}));
	C(glLightfv, (uint32)GL_LIGHT0, (uint32)GL_DIFFUSE, floats({0, 0, 0, 1}));
	C(glLightfv, (uint32)GL_LIGHT0, (uint32)GL_SPECULAR, floats({1, 1, 1, 1}));
	const uint32 FB = 0x408;
	C(glMaterialfv, FB, (uint32)GL_AMBIENT, floats({0, 0, 0, 1}));
	C(glMaterialfv, FB, (uint32)GL_DIFFUSE, floats({0, 0, 0, 1}));
	C(glMaterialfv, FB, (uint32)GL_SPECULAR, floats({1, 0, 0, 1}));
	C(glMaterialfv, FB, (uint32)GL_EMISSION, floats({0, 0.5f, 0, 1}));
	C(glMaterialf, FB, (uint32)GL_SHININESS, 1.0);
	C(glNormal3f, 0.0, 0.0, 1.0);
	C(glEnable, (uint32)GL_TEXTURE_2D);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 1.0);
	clear();
	quad_z(0);
	check_pixel("lit, one colour: the texture dims the highlight", 32, 24, 0x804000);
	C(glEnable, (uint32)GL_COLOR_SUM_EXT);
	quad_z(0);
	check_pixel("...and the secondary colour is 0, whatever the current one", 32, 24, 0x804000);
	C(glDisable, (uint32)GL_COLOR_SUM_EXT);
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (uint32)GL_SEPARATE_SPECULAR_COLOR);
	quad_z(0);
	check_pixel("lit, the highlight apart: added after the texture, with no GL_COLOR_SUM_EXT", 32, 24, 0xff4000);
	C(glDisable, (uint32)GL_TEXTURE_2D);
	clear();
	quad_z(0);
	check_pixel("...and with no texture", 32, 24, 0xff8000);

	// Two sides: a back face takes the back material's highlight
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_TWO_SIDE, 1);
	C(glMaterialfv, 0x405, (uint32)GL_SPECULAR, floats({0, 0, 1, 1}));
	C(glNormal3f, 0.0, 0.0, -1.0);
	clear();
	quad_z(0, true);
	check_pixel("a back face: the back material's highlight", 32, 24, 0x0080ff);
	clear();
	quad_z(0);
	check_pixel("...and the front face, turned from the light, none", 32, 24, 0x008000);
	C(glShadeModel, (uint32)GL_FLAT);
	clear();
	quad_z(0, true);
	check_pixel("...flat too", 32, 24, 0x0080ff);
	C(glShadeModel, (uint32)GL_SMOOTH);

	// The raster position is lit as a vertex is
	C(glNormal3f, 0.0, 0.0, 1.0);
	C(glLightModeli, (uint32)GL_LIGHT_MODEL_TWO_SIDE, 0);
	clear();
	C(glRasterPos2f, -0.5, -0.5);
	C(glBitmap, 8, 8, 0.0, 0.0, 0.0, 0.0, bytes(std::vector<uint8>(8, 0xff)));
	check_pixel("glBitmap, lit with the highlight apart", 18, 14, 0xff8000);
	C(glGetFloatv, (uint32)GL_CURRENT_RASTER_COLOR, scratch);
	check("...and GL_CURRENT_RASTER_COLOR is the primary colour", get_float(scratch) == 0 && get_float(scratch + 4) == 0.5f);

	C(glLightModeli, (uint32)GL_LIGHT_MODEL_COLOR_CONTROL, (uint32)GL_SINGLE_COLOR);
	C(glDisable, (uint32)GL_LIGHT0);
	C(glDisable, (uint32)GL_LIGHTING);
	C(glSecondaryColor3fEXT, 0.0, 0.0, 0.0);
	C(glColor3f, 1.0, 1.0, 1.0);
	C(glDeleteTextures, 1, scratch + 128);
	check_error("the secondary colour's drawing", GL_NO_ERROR);
}

static void secondary_tests()
{
	secondary_state();
	secondary_drawing();
}
