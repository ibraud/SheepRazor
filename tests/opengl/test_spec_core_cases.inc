// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The cases of test_spec_core.cpp, a function for each area.

// --- glDrawRangeElements (2.8) ---

static void draw_range_cases()
{
	group = "glDrawRangeElements";
	fresh();
	// A quad over the left half of the window, as vertices 2 to 5 of an array
	const uint32 verts = floats({9, 9, 9, 9, -1, -1, 0, -1, 0, 1, -1, 1});
	const uint32 idx = shorts({2, 3, 4, 2, 4, 5});
	C(glEnableClientState, GL_VERTEX_ARRAY);
	C(glVertexPointer, 2, GL_FLOAT, 0, verts);
	clear_to(0, 0, 0, 0);
	C(glColor4f, 1.0f, 0.0f, 0.0f, 1.0f);
	C(glDrawRangeElements, GL_TRIANGLES, 2, 5, 6, GL_UNSIGNED_SHORT, idx);
	expect_error("a draw", 0);
	expect_pixel("the range's triangles are drawn", 10, 20, 0xff0000);
	expect_pixel("and nothing else", 50, 20, 0x000000);

	C(glDrawRangeElements, GL_TRIANGLES, 5, 2, 6, GL_UNSIGNED_SHORT, idx);
	expect_error("end below start", GL_INVALID_VALUE);
	C(glDrawRangeElements, GL_TRIANGLES, 2, 5, -1, GL_UNSIGNED_SHORT, idx);
	expect_error("a negative count", GL_INVALID_VALUE);
	C(glDrawRangeElements, GL_POLYGON + 1, 2, 5, 6, GL_UNSIGNED_SHORT, idx);
	expect_error("a mode that is none", GL_INVALID_ENUM);
	C(glDrawRangeElements, GL_TRIANGLES, 2, 5, 6, GL_FLOAT, idx);
	expect_error("a type that is no index type", GL_INVALID_ENUM);
	C(glBegin, GL_TRIANGLES);
	C(glDrawRangeElements, GL_TRIANGLES, 2, 5, 6, GL_UNSIGNED_SHORT, idx);
	C(glEnd);
	expect_error("between glBegin and glEnd", GL_INVALID_OPERATION);

	check("GL_MAX_ELEMENTS_VERTICES", get_int(GL_MAX_ELEMENTS_VERTICES) >= 1024 && error() == 0);
	check("GL_MAX_ELEMENTS_INDICES", get_int(GL_MAX_ELEMENTS_INDICES) >= 1024 && error() == 0);

	// In a display list the indices are kept with the call
	C(glNewList, 1, GL_COMPILE);
	C(glDrawRangeElements, GL_TRIANGLES, 2, 5, 6, GL_UNSIGNED_SHORT, idx);
	C(glEndList);
	clear_to(0, 0, 0, 0);
	C(glColor4f, 0.0f, 1.0f, 0.0f, 1.0f);
	C(glCallList, 1);
	expect_pixel("drawn from a display list", 10, 20, 0x00ff00);
}

// --- Blending (4.1.6, with the constant factors of EXT_blend_color) ---

static void blend_cases()
{
	group = "blend";
	fresh();
	static const uint32 all[] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
		GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_ALPHA_SATURATE,
		GL_CONSTANT_COLOR_EXT, GL_ONE_MINUS_CONSTANT_COLOR_EXT, GL_CONSTANT_ALPHA_EXT, GL_ONE_MINUS_CONSTANT_ALPHA_EXT};
	bool taken = true;
	for (uint32 s : all)
		for (uint32 d : all) {
			C(glBlendFunc, s, d);
			taken = taken && error() == 0 && (uint32)get_int(GL_BLEND_SRC) == s && (uint32)get_int(GL_BLEND_DST) == d;
		}
	check("every factor is taken as source and as destination", taken);
	C(glBlendFunc, 0x8005, GL_ONE);
	expect_error("a source that is no factor", GL_INVALID_ENUM);
	C(glBlendFunc, GL_ONE, 0x300 - 1);
	expect_error("a destination that is no factor", GL_INVALID_ENUM);

	// The 1.2 names do what the EXT names do
	C(glBlendColor, 0.25f, 0.5f, 0.75f, 2.0f);
	check("glBlendColor sets the colour, clamped", near(get_f(GL_BLEND_COLOR_EXT, 0), 0.25) && near(get_f(GL_BLEND_COLOR_EXT, 1), 0.5)
		&& near(get_f(GL_BLEND_COLOR_EXT, 2), 0.75) && near(get_f(GL_BLEND_COLOR_EXT, 3), 1));
	C(glBlendEquation, GL_FUNC_SUBTRACT_EXT);
	check("glBlendEquation sets the equation", get_int(GL_BLEND_EQUATION_EXT) == GL_FUNC_SUBTRACT_EXT && error() == 0);
	C(glBlendEquation, GL_ONE);
	expect_error("glBlendEquation with a mode that is none", GL_INVALID_ENUM);
	check("which leaves the equation", get_int(GL_BLEND_EQUATION_EXT) == GL_FUNC_SUBTRACT_EXT);
	C(glBlendEquation, GL_FUNC_ADD_EXT);

	// Pictures: destination (0.2, 0.4, 0.6, 0.8), source (1, 0.5, 0.25, 0.5), constant (0.5, 0.25, 1, 0.75)
	struct { uint32 s, d; float want[4]; const char *what; } cases[] = {
		{GL_CONSTANT_COLOR_EXT, GL_ZERO, {0.5f, 0.125f, 0.25f, 0.375f}, "constant colour times source"},
		{GL_ZERO, GL_CONSTANT_COLOR_EXT, {0.1f, 0.1f, 0.6f, 0.6f}, "constant colour times destination"},
		{GL_ONE_MINUS_CONSTANT_COLOR_EXT, GL_ZERO, {0.5f, 0.375f, 0, 0.125f}, "one minus constant colour"},
		{GL_CONSTANT_ALPHA_EXT, GL_ZERO, {0.75f, 0.375f, 0.1875f, 0.375f}, "constant alpha times source"},
		{GL_ZERO, GL_ONE_MINUS_CONSTANT_ALPHA_EXT, {0.05f, 0.1f, 0.15f, 0.2f}, "one minus constant alpha times destination"},
		{GL_CONSTANT_ALPHA_EXT, GL_ONE_MINUS_CONSTANT_ALPHA_EXT, {0.8f, 0.475f, 0.3375f, 0.575f}, "a fade by the constant alpha"},
		{GL_CONSTANT_COLOR_EXT, GL_ONE_MINUS_CONSTANT_COLOR_EXT, {0.6f, 0.425f, 0.25f, 0.575f}, "a fade by the constant colour"},
		// Colour and alpha constants together: no single constant does both
		{GL_CONSTANT_COLOR_EXT, GL_ONE_MINUS_CONSTANT_ALPHA_EXT, {0.55f, 0.225f, 0.4f, 0.575f}, "constant colour, one minus constant alpha"},
		{GL_ONE_MINUS_CONSTANT_ALPHA_EXT, GL_CONSTANT_COLOR_EXT, {0.35f, 0.225f, 0.6625f, 0.725f}, "one minus constant alpha, constant colour"},
		// The factors OpenGL 1.1 had for one side only
		{GL_SRC_COLOR, GL_ZERO, {1, 0.25f, 0.0625f, 0.25f}, "source colour as the source factor"},
		{GL_ZERO, GL_DST_COLOR, {0.04f, 0.16f, 0.36f, 0.64f}, "destination colour as the destination factor"},
		{GL_ONE_MINUS_SRC_COLOR, GL_ONE_MINUS_DST_COLOR, {0.16f, 0.49f, 0.4275f, 0.41f}, "their complements"},
		{GL_ZERO, GL_SRC_ALPHA_SATURATE, {0.04f, 0.08f, 0.12f, 0.8f}, "saturate as the destination factor"},
	};
	C(glBlendColor, 0.5f, 0.25f, 1.0f, 0.75f);
	for (auto &k : cases) {
		C(glDisable, GL_BLEND);
		fill(0.2f, 0.4f, 0.6f, 0.8f);
		C(glEnable, GL_BLEND);
		C(glBlendFunc, k.s, k.d);
		fill(1, 0.5f, 0.25f, 0.5f);
		uint32 want = 0;
		for (int i = 0; i < 4; i++)
			want |= (uint32)(k.want[i] * 255 + 0.5f) << (i == 3 ? 24 : 16 - 8 * i);
		expect_pixel(k.what, 30, 20, want, true, 2);
	}
	// With a depth test and a stencil count: each fragment once
	C(glDisable, GL_BLEND);
	C(glClearStencil, 0);
	clear_to(0, 0, 0, 0);
	fill(0.2f, 0.4f, 0.6f, 0.8f);
	C(glEnable, GL_BLEND);
	C(glEnable, GL_DEPTH_TEST);
	C(glEnable, GL_STENCIL_TEST);
	C(glStencilFunc, GL_ALWAYS, 0, 0xff);
	C(glStencilOp, GL_KEEP, GL_INCR, GL_INCR);
	C(glBlendFunc, GL_CONSTANT_COLOR_EXT, GL_ONE_MINUS_CONSTANT_ALPHA_EXT);
	C(glColor4f, 1.0f, 0.5f, 0.25f, 0.5f);
	C(glBegin, GL_QUADS);
	for (int pass = 0; pass < 2; pass++) {		// Two quads, one over the other, the second nearer
		const float z = pass ? -0.5f : 0.5f;
		C(glVertex3f, -1.0f, -1.0f, z); C(glVertex3f, 1.0f, -1.0f, z); C(glVertex3f, 1.0f, 1.0f, z); C(glVertex3f, -1.0f, 1.0f, z);
	}
	C(glEnd);
	// (d * 0.25 + s * c) * 0.25 + s * c
	expect_pixel("two blended layers of one draw, colour and alpha constants", 30, 20, 0x84a32e59, true, 3);
	C(glReadPixels, 30, 20, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, scratch);
	check("the stencil counts each layer once", ReadMacInt8(scratch) == 2);

	// The equations ignore nothing but GL_MIN and GL_MAX's factors
	C(glDisable, GL_DEPTH_TEST);
	C(glDisable, GL_STENCIL_TEST);
	C(glDisable, GL_BLEND);
	fill(0.2f, 0.4f, 0.6f, 0.8f);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_CONSTANT_COLOR_EXT, GL_ONE);
	C(glBlendEquation, GL_FUNC_REVERSE_SUBTRACT_EXT);
	fill(1, 0.5f, 0.25f, 0.5f);
	expect_pixel("destination less source times the constant", 30, 20, 0x6c004659, true, 2);
}

// --- Display lists (5.4): an image is read when the list is made ---

static void list_image_cases()
{
	group = "images in display lists";
	fresh();
	clear_to(0, 0, 0, 0);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const uint32 bits = bytes({0xff, 0xff, 0xff, 0xff});		// 8 by 4, all set
	const uint32 px = bytes({0, 255, 0, 255, 0, 255, 0, 255});	// Two green pixels
	C(glNewList, 5, GL_COMPILE);
	C(glColor4f, 1.0f, 0.0f, 0.0f, 1.0f);
	C(glRasterPos2f, -1.0f, -1.0f);
	C(glBitmap, 8, 4, 0.0f, 0.0f, 0.0f, 0.0f, bits);
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glDrawPixels, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	C(glEndList);
	// The guest's memory changes, and so does its pixel storage
	memset(Mac2HostAddr(bits), 0, 4);
	memset(Mac2HostAddr(px), 0, 8);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 8);
	C(glPixelStorei, GL_UNPACK_SKIP_PIXELS, 3);
	C(glCallList, 5);
	expect_error("the list runs", 0);
	expect_pixel("glBitmap draws the bits it was made with", 3, 2, 0xff0000);
	expect_pixel("glDrawPixels draws the pixels it was made with", 33, 24, 0x00ff00);
	check("the pixel storage is the caller's again", get_int(GL_UNPACK_SKIP_PIXELS) == 3 && get_int(GL_UNPACK_ALIGNMENT) == 8);
}

// --- glAccum (4.2.4) ---

static void accum_cases()
{
	group = "glAccum";
	fresh(false);
	C(glAccum, 0x0100, 1.0f);
	expect_error("no accumulation buffer: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glAccum, 0x0BAD, 1.0f);
	expect_error("an operation that is none, with no buffer: GL_INVALID_ENUM", GL_INVALID_ENUM);
	fresh();
	C(glAccum, 0x0BAD, 1.0f);
	expect_error("an operation that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	fill(0.75f, 0.5f, 0.25f, 1);
	C(glAccum, 0x0101, 1.0f);			// GL_LOAD
	C(glAccum, 0x0102, 2.0f);			// GL_RETURN
	expect_error("load and return", 0);
	expect_pixel("GL_RETURN clamps at 1", 10, 10, 0xffff80);
	C(glAccum, 0x0101, -1.0f);			// The buffer holds what was returned, negated
	C(glAccum, 0x0102, -0.5f);
	expect_pixel("the values are signed: -1 times -0.5", 10, 10, 0x808040);
	C(glAccum, 0x0102, 1.0f);
	expect_pixel("GL_RETURN clamps at 0", 10, 10, 0x000000);
	C(glAccum, 0x0103, -1.0f);			// GL_MULT
	C(glAccum, 0x0102, 1.0f);
	expect_pixel("GL_MULT with a negative value", 10, 10, 0xffff80);
	C(glAccum, 0x0104, -0.5f);			// GL_ADD
	C(glAccum, 0x0102, 1.0f);
	expect_pixel("GL_ADD with a negative value", 10, 10, 0x808000);
}

// --- What glGet gives as integers (6.1.2), and values taken as set ---

static void query_cases()
{
	group = "glGet";
	fresh();
	C(glPolygonOffset, 1.5f, 2.5f);
	check("a float is rounded to the nearest integer", get_int(0x8038) == 2 && get_int(0x2A00) == 3);
	C(glColor4f, 1.0f, -1.0f, 0.5f, 0.0f);
	check("a colour: 1 is the greatest integer, -1 the least, 0 is 0",
		get_int(0x0B00, 0) == 0x7fffffff && get_int(0x0B00, 1) == (int)0x80000000 && get_int(0x0B00, 2) == 0x3fffffff
		&& get_int(0x0B00, 3) == 0);
	C(glFogf, 0x0B63, -5.5f);			// GL_FOG_START
	expect_error("a negative GL_FOG_START", 0);
	check("GL_FOG_START as set", get_f(0x0B63) == -5.5f && get_int(0x0B63) == -5);
	C(glFogf, 0x0B62, 0.25f);
	check("GL_FOG_DENSITY as set", get_f(0x0B62) == 0.25f);
	C(glFogf, 0x0B62, -0.25f);
	expect_error("a negative GL_FOG_DENSITY: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glPixelZoom, 2.5f, -0.75f);
	check("the zoom as set", get_f(0x0D16) == 2.5f && get_f(0x0D17) == -0.75f && get_int(0x0D16) == 3);
	C(glPixelStorei, 0x0D00, 7);		// GL_PACK_SWAP_BYTES
	C(glPixelStorei, 0x0D01, -1);		// GL_PACK_LSB_FIRST
	expect_error("the pack flags take any number", 0);
	check("and answer 1", get_int(0x0D00) == 1 && get_int(0x0D01) == 1);
	C(glPixelStorei, 0x0D00, 0);
	C(glPixelStorei, 0x0D01, 0);
	C(glPixelStoref, 0x0D05, 2.4f);		// GL_PACK_ALIGNMENT
	expect_error("glPixelStoref rounds a float", 0);
	check("2.4 is 2", get_int(0x0D05) == 2);
	C(glPixelStoref, 0x0D05, 3.6f);
	expect_error("3.6 is 4", 0);
	check("3.6 is 4, set", get_int(0x0D05) == 4);
	C(glPixelStoref, 0x0D05, 2.6f);
	expect_error("2.6 is 3, no alignment: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glPixelStoref, 0x0D02, 2.6f);		// GL_PACK_ROW_LENGTH
	check("a row length of 2.6 is 3", get_int(0x0D02) == 3);
	C(glPixelStorei, 0x0D02, 0);

	C(glBindTexture, GL_TEXTURE_2D, 7);
	C(glBindTexture, GL_TEXTURE_2D, 8);
	WriteMacInt32(scratch + 64, 7); WriteMacInt32(scratch + 68, 8);
	C(glPrioritizeTextures, 2, scratch + 64, floats({0.25f, 0.5f}));
	C(glGetTexParameterfv, GL_TEXTURE_2D, 0x8066, scratch);
	check("glPrioritizeTextures sets a bound texture's priority", get_float(scratch) == 0.5f);
	C(glGetTexParameteriv, GL_TEXTURE_2D, 0x8066, scratch);
	check("a priority of 0.5 is 1 as an integer", ReadMacInt32(scratch) == 1);
	C(glMaterialfv, GL_FRONT, 0x1200, floats({1, -1, 0.5f, 0}));	// GL_AMBIENT
	C(glGetMaterialiv, GL_FRONT, 0x1200, scratch);
	check("glGetMaterialiv scales a colour as glGetIntegerv does", ReadMacInt32(scratch) == 0x7fffffff
		&& ReadMacInt32(scratch + 4) == 0x80000000 && ReadMacInt32(scratch + 8) == 0x3fffffff && ReadMacInt32(scratch + 12) == 0);
}

// --- Values the specification refuses or takes ---

static void value_cases()
{
	group = "values";
	fresh();
	C(glLightf, 0x4000, 0x1205, 128.0f);		// GL_SPOT_EXPONENT
	expect_error("a spot exponent of 128", 0);
	C(glLightf, 0x4000, 0x1205, 128.5f);
	expect_error("a spot exponent over 128: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glGetLightfv, 0x4000, 0x1205, scratch);
	check("and it stays as it was", get_float(scratch) == 128.0f);
	C(glMaterialf, GL_FRONT, 0x1601, 128.5f);	// GL_SHININESS
	expect_error("a shininess over 128: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexGeni, 0x2000, 0x2501, 1);			// GL_S, GL_OBJECT_PLANE
	expect_error("glTexGeni with a plane: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexGenf, 0x2000, 0x2502, 1.0f);			// GL_EYE_PLANE
	expect_error("glTexGenf with a plane: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexGenfv, 0x2000, 0x2501, floats({1, 2, 3, 4}));
	expect_error("glTexGenfv with a plane", 0);
	C(glLineStipple, 300, 0x5555);
	check("glLineStipple's factor goes up to 256", get_int(0x0B26) == 256);
	C(glBegin, 10);
	expect_error("glBegin with a mode that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glVertex2f, 0.0f, 0.0f);
	C(glEnd);
	expect_error("and glEnd is then outside glBegin: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
}

// --- The raster position (2.12) ---

static void raster_cases()
{
	group = "raster position";
	fresh();
	C(glMatrixMode, GL_PROJECTION);
	C(glLoadMatrixf, floats({1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 2}));	// w is 2
	C(glMatrixMode, GL_TEXTURE);
	C(glLoadMatrixf, floats({2, 0, 0, 0,  0, 2, 0, 0,  0, 0, 2, 0,  0, 0, 0, 2}));
	C(glMatrixMode, GL_MODELVIEW);
	C(glTexCoord4f, 1.0f, 2.0f, 3.0f, 4.0f);
	C(glRasterPos3f, 1.0f, 1.0f, -1.0f);
	check("valid", get_int(0x0B08) == 1);
	check("window x, y and z, and the clip coordinate w", get_f(0x0B07, 0) == 48 && get_f(0x0B07, 1) == 36
		&& get_f(0x0B07, 2) == 0.25f && get_f(0x0B07, 3) == 2);
	check("all four texture coordinates through the texture matrix", get_f(0x0B06, 0) == 2 && get_f(0x0B06, 1) == 4
		&& get_f(0x0B06, 2) == 6 && get_f(0x0B06, 3) == 8);
	check("the distance has no sign", get_f(0x0B09) == 1);
	C(glTexGeni, 0x2000, 0x2500, 0x2401);		// GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR
	C(glTexGenfv, 0x2000, 0x2501, floats({0, 0, 0, 5}));
	C(glEnable, 0x0C60);						// GL_TEXTURE_GEN_S
	C(glRasterPos3f, 0.0f, 0.0f, 0.0f);
	check("a generated coordinate", get_f(0x0B06, 0) == 10 && get_f(0x0B06, 1) == 4);
	// Feedback gives the clip coordinate w with a 4D vertex
	const uint32 buf = alloc(4 * 32);
	C(glFeedbackBuffer, 32, 0x0604, buf);		// GL_4D_COLOR_TEXTURE
	C(glRenderMode, 0x1C01);
	C(glBitmap, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0);
	check("feedback: a bitmap's vertex with w", C(glRenderMode, 0x1C00) == 13 && get_float(buf + 16) == 2);
}

static void run_cases()
{
	draw_range_cases();
	blend_cases();
	list_image_cases();
	accum_cases();
	query_cases();
	value_cases();
	raster_cases();
}
