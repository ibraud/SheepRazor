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
	// EXT_draw_range_elements' name is the same call
	clear_to(0, 0, 0, 0);
	C(glDrawRangeElementsEXT, GL_TRIANGLES, 2, 5, 6, GL_UNSIGNED_SHORT, idx);
	expect_error("glDrawRangeElementsEXT", 0);
	expect_pixel("glDrawRangeElementsEXT draws", 10, 20, 0xff0000);
	C(glDrawRangeElementsEXT, GL_TRIANGLES, 5, 2, 6, GL_UNSIGNED_SHORT, idx);
	expect_error("glDrawRangeElementsEXT, end below start", GL_INVALID_VALUE);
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
	// OpenGL 1.2's names for the sizes drawn without antialiasing (3.3, 3.4):
	// a size is rounded to a whole number of pixels, at least 1, and held
	// to the greatest
	C(glGetFloatv, 0x846D, scratch);	// GL_ALIASED_POINT_SIZE_RANGE
	expect_error("GL_ALIASED_POINT_SIZE_RANGE is a name", 0);
	check("GL_ALIASED_POINT_SIZE_RANGE is 1 to 50", get_f(0x846D, 0) == 1 && get_f(0x846D, 1) == 50);
	check("GL_ALIASED_LINE_WIDTH_RANGE is 1 to 10", get_f(0x846E, 0) == 1 && get_f(0x846E, 1) == 10);
	check("as integers", get_int(0x846D, 1) == 50 && get_int(0x846E, 1) == 10);
	check("GL_SMOOTH_POINT_SIZE_RANGE and GL_SMOOTH_LINE_WIDTH_RANGE stay",
		get_f(0x0B12, 0) == 0 && get_f(0x0B12, 1) == 50 && get_f(0x0B22, 0) == 0 && get_f(0x0B22, 1) == 10);
	expect_error("no error from them", 0);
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
	C(glColor3b, 127, 0, -128);
	check("glColor3b: 127 is 1, 0 is 1/255 and -128 is -1 (table 2.6)", get_f(0x0B00, 0) == 1 && near(get_f(0x0B00, 1), 1 / 255.0)
		&& get_f(0x0B00, 2) == -1);
	check("and glGetIntegerv gives the same numbers back", get_int(0x0B00, 0) == 0x7fffffff && get_int(0x0B00, 2) == (int)0x80000000);
	C(glColor3i, 0x7fffffff, 0, (int)0x80000000);
	check("glColor3i the same", get_f(0x0B00, 0) == 1 && get_f(0x0B00, 2) == -1 && get_int(0x0B00, 1) == 0);
	C(glNormal3s, 32767, 0, -32768);
	check("glNormal3s the same", get_f(0x0B02, 0) == 1 && get_f(0x0B02, 2) == -1);
	C(glEdgeFlag, 7);
	check("glEdgeFlag keeps a flag", get_int(0x0B43) == 1);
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

// --- Numbers past an integer's range ---

// A float or double made an integer that is past what 32 bits hold is the
// greatest or the least integer there is, as on the PowerPC that Apple's
// library ran on, and a NaN is 0 (0x80000000 there): on every host. C++
// leaves those conversions undefined, and an x86 host's give 0x80000000
// for all of them.
static void range_cases()
{
	group = "numbers past an integer's range";
	fresh();
	C(glPixelTransferf, 0x0D12, 1e10f);				// GL_INDEX_SHIFT
	check("an index shift of 1e10 is the greatest integer", get_int(0x0D12) == 0x7fffffff);
	C(glPixelTransferf, 0x0D12, -1e10f);
	check("...-1e10 the least", get_int(0x0D12) == (int)0x80000000);
	C(glPixelTransferf, 0x0D12, (float)NAN);
	check("...and a NaN 0", get_int(0x0D12) == 0);
	C(glPixelTransferf, 0x0D13, 1e10f);				// GL_INDEX_OFFSET
	check("an index offset of 1e10 is the greatest integer", get_int(0x0D13) == 0x7fffffff);
	C(glPixelTransferi, 0x0D13, 0);
	C(glPixelStoref, 0x0CF0, 1e10f);				// GL_UNPACK_SWAP_BYTES
	check("glPixelStoref with 1e10 is on", get_int(0x0CF0) == 1);
	C(glPixelStorei, 0x0CF0, 0);
	C(glPixelMapfv, 0x0C71, 2, floats({1e10f, -1e10f}));	// GL_PIXEL_MAP_S_TO_S
	C(glGetPixelMapuiv, 0x0C71, scratch);
	check("a stencil map's values the same", ReadMacInt32(scratch) == 0x7fffffff && ReadMacInt32(scratch + 4) == 0x80000000);

	// Stencil values: an index is masked to the stencil's 8 bits (4.3.1)
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glPixelStorei, 0x0D05, 1);					// GL_PACK_ALIGNMENT
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glDrawPixels, 4, 1, GL_STENCIL_INDEX, GL_FLOAT, floats({1e10f, -1e10f, (float)NAN, 3.7f}));
	expect_error("stencil values of 1e10, -1e10, a NaN and 3.7", 0);
	C(glReadPixels, 32, 24, 4, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, scratch);
	check("are 0xff, 0, 0 and 3", ReadMacInt8(scratch) == 0xff && ReadMacInt8(scratch + 1) == 0 && ReadMacInt8(scratch + 2) == 0
		&& ReadMacInt8(scratch + 3) == 3);
	C(glPixelTransferi, 0x0D13, 0x7fffffff);
	C(glReadPixels, 32, 24, 2, 1, GL_STENCIL_INDEX, GL_UNSIGNED_INT, scratch);
	check("read back with an offset of 0x7fffffff: 0xff plus it is the 32-bit sum, through a float",
		ReadMacInt32(scratch) == 0x80000100);
	check("...and 0 plus it 0x7fffffff", ReadMacInt32(scratch + 4) == 0x7fffffff);
	C(glPixelTransferi, 0x0D13, 0);
	C(glPixelTransferf, 0x0D12, -1e10f);
	C(glReadPixels, 35, 24, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, scratch);
	check("a shift of the least integer moves nothing (its low 5 bits are 0)", ReadMacInt8(scratch) == 3);
	C(glPixelTransferi, 0x0D12, 0);

	// Texture levels
	C(glTexParameterf, GL_TEXTURE_2D, 0x813D, 1e10f);	// GL_TEXTURE_MAX_LEVEL
	C(glGetTexParameteriv, GL_TEXTURE_2D, 0x813D, scratch);
	check("a max level of 1e10 is the greatest integer", ReadMacInt32(scratch) == 0x7fffffff);
	C(glTexParameteri, GL_TEXTURE_2D, 0x813D, 0x7fffffff);
	C(glGetTexParameteriv, GL_TEXTURE_2D, 0x813D, scratch);
	check("...and so is one of 0x7fffffff", ReadMacInt32(scratch) == 0x7fffffff);
	C(glTexParameterf, GL_TEXTURE_2D, 0x813D, (float)NAN);
	expect_error("a max level of NaN is not below 0", 0);
	C(glGetTexParameteriv, GL_TEXTURE_2D, 0x813D, scratch);
	check("...and is 0", ReadMacInt32(scratch) == 0);
	C(glTexParameteri, GL_TEXTURE_2D, 0x813D, 1000);
	C(glTexParameterf, GL_TEXTURE_2D, 0x813A, -1e10f);	// GL_TEXTURE_MIN_LOD
	C(glGetTexParameterfv, GL_TEXTURE_2D, 0x813A, scratch);
	check("a least level of detail of -1e10 is kept", get_float(scratch) == -1e10f);
	C(glTexParameterf, GL_TEXTURE_2D, 0x813A, -1000.0f);

	// Fog, evaluators and the raster position
	C(glFogf, 0x0B64, 1e10f);						// GL_FOG_END
	check("a fog end of 1e10 is kept", get_f(0x0B64) == 1e10f);
	check("...and as an integer is the greatest", get_int(0x0B64) == 0x7fffffff);
	C(glFogf, 0x0B63, (float)NAN);					// GL_FOG_START
	check("a fog start of NaN as an integer is 0", get_int(0x0B63) == 0);
	C(glFogf, 0x0B63, 0.0f);
	C(glFogf, 0x0B64, 1.0f);
	C(glMap1f, 0x0D97, 0.0f, 1.0f, 3, 2, floats({1e10f, (float)NAN, -1e10f, 1.4f, 2.6f, -3.5f}));	// GL_MAP1_VERTEX_3
	C(glGetMapiv, 0x0D97, 0x0A00, scratch);			// GL_COEFF
	check("glGetMapiv rounds control points, and keeps those past the range in it",
		(int32)ReadMacInt32(scratch) == 0x7fffffff && ReadMacInt32(scratch + 4) == 0 && ReadMacInt32(scratch + 8) == 0x80000000
		&& ReadMacInt32(scratch + 12) == 1 && ReadMacInt32(scratch + 16) == 3 && (int32)ReadMacInt32(scratch + 20) == -3);
	clear_to(0, 0, 0, 0);
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glBitmap, 0, 0, 0.0f, 0.0f, 3e9f, 0.0f, bytes({0}));
	check("glBitmap moves the raster position 3e9 on", get_f(0x0B07) == 32.0f + 3e9f);	// GL_CURRENT_RASTER_POSITION
	C(glDrawPixels, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes({255, 255, 255, 255}));
	expect_pixel("a picture there is out of the window", 32, 24, 0x000000);
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glDrawPixels, 1, 1, GL_RGBA, GL_FLOAT, floats({(float)NAN, 1.0f, (float)NAN, 1.0f}));
	expect_pixel("a colour component of NaN is 0", 32, 24, 0x00ff00);
	C(glPixelTransferf, 0x0D14, 0.5f);				// GL_RED_SCALE: the colours go through the transfer
	C(glDrawPixels, 1, 1, GL_RGBA, GL_FLOAT, floats({(float)NAN, 1.0f, (float)NAN, 1.0f}));
	expect_pixel("...through the pixel transfer too", 32, 24, 0x00ff00);
	C(glPixelTransferf, 0x0D14, 1.0f);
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

	group = "selection and feedback";
	fresh();
	// A flat triangle has its last vertex's colour, clamped
	C(glShadeModel, 0x1D00);					// GL_FLAT
	C(glFeedbackBuffer, 32, 0x0602, buf);		// GL_3D_COLOR
	C(glRenderMode, 0x1C01);
	C(glBegin, GL_TRIANGLES);
	C(glColor4f, 1.0f, 0.0f, 0.0f, 1.0f); C(glVertex2f, -0.5f, -0.5f);
	C(glColor4f, 0.0f, 1.0f, 0.0f, 1.0f); C(glVertex2f, 0.5f, -0.5f);
	C(glColor4f, 0.25f, 2.0f, -1.0f, 1.0f); C(glVertex2f, 0.0f, 0.5f);
	C(glEnd);
	check("feedback: one triangle", C(glRenderMode, 0x1C00) == 23);
	check("feedback: flat shading gives each vertex the last one's colour, clamped", get_float(buf + 4 * 5) == 0.25f
		&& get_float(buf + 4 * 6) == 1 && get_float(buf + 4 * 7) == 0 && get_float(buf + 4 * 12) == 0.25f && get_float(buf + 4 * 20) == 1);
	// A shininess of 0: the specular term is whole all over the lit side (2.13.1)
	C(glShadeModel, 0x1D01);
	C(glEnable, 0x0B50);						// GL_LIGHTING
	C(glEnable, 0x4000);
	C(glMaterialfv, GL_FRONT, 0x1602, floats({0, 0, 0, 1}));		// GL_AMBIENT_AND_DIFFUSE
	C(glMaterialfv, GL_FRONT, 0x1202, floats({0.5f, 0.5f, 0.5f, 1}));	// GL_SPECULAR
	C(glMaterialf, GL_FRONT, 0x1601, 0.0f);
	C(glNormal3f, 0.6f, 0.0f, 0.8f);
	C(glFeedbackBuffer, 32, 0x0602, buf);
	C(glRenderMode, 0x1C01);
	C(glBegin, GL_POINTS);
	C(glVertex2f, 0.0f, 0.0f);
	C(glEnd);
	check("feedback: one point", C(glRenderMode, 0x1C00) == 8);
	check("lighting: with a shininess of 0 the specular colour is whole", near(get_float(buf + 4 * 4), 0.5));
	// Two-sided lighting: a back face has the back material's colour, lit
	// from behind (2.13.1): here only the ambient light's 0.2 times the back
	// material's ambient 0.2
	C(glLightModeli, 0x0B52, 1);				// GL_LIGHT_MODEL_TWO_SIDE
	C(glNormal3f, 0.0f, 0.0f, 1.0f);
	C(glFeedbackBuffer, 32, 0x0602, buf);
	C(glRenderMode, 0x1C01);
	C(glBegin, GL_TRIANGLES);
	C(glVertex2f, -0.5f, -0.5f); C(glVertex2f, 0.0f, 0.5f); C(glVertex2f, 0.5f, -0.5f);
	C(glEnd);
	check("feedback: one back face", C(glRenderMode, 0x1C00) == 23);
	check("two-sided lighting: feedback gives a back face the back colour", near(get_float(buf + 4 * 5), 0.04)
		&& near(get_float(buf + 4 * 12), 0.04) && near(get_float(buf + 4 * 19), 0.04));
	C(glLightModeli, 0x0B52, 0);
	C(glDisable, 0x0B50);
	// The raster position is a hit at its own depth
	C(glSelectBuffer, 16, buf);
	C(glRenderMode, 0x1C02);
	C(glInitNames);
	C(glPushName, 9);
	C(glRasterPos3f, 0.0f, 0.0f, 0.5f);			// Window z 0.75
	check("selection: glRasterPos is a hit", C(glRenderMode, 0x1C00) == 1);
	check("at the position's depth", ReadMacInt32(buf + 4) >= 0xbffff000 && ReadMacInt32(buf + 4) <= 0xc0001000);
}

// --- Images: textures, glReadPixels and glDrawPixels (3.6.4, 3.8, 4.3, 6.1.4) ---

static uint32 tex_get(uint32 target, uint32 format, int i = 0)
{
	C(glPixelStorei, 0x0D05, 1);
	C(glGetTexImage, target, 0, format, 0x1401, scratch + 256);
	return ReadMacInt32(scratch + 256 + 4 * i);
}

static void image_cases()
{
	group = "texture images";
	fresh();
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const uint32 px = bytes({255, 128, 64, 32,  1, 2, 3, 4,  5, 6, 7, 8,  9, 10, 11, 12});
	C(glTexImage2D, GL_TEXTURE_2D, 0, 0x1234, 2, 2, 0, GL_RGBA, 0x1401, px);
	expect_error("an internal format that is none: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 2, GL_RGBA, 0x1401, px);
	expect_error("a border of 2: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, 0x0BAD, 0x1401, px);
	expect_error("a format that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, 0x1902, 0x1401, px);
	expect_error("depths as a texture image: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 3, 2, 0, GL_RGBA, 0x1401, px);
	expect_error("a width of 3: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage2D, GL_TEXTURE_2D, -1, GL_RGBA, 2, 2, 0, GL_RGBA, 0x1401, px);
	expect_error("a level below 0: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, 0x8363, px);
	expect_error("a packed type of three fields with GL_RGBA: GL_INVALID_OPERATION", GL_INVALID_OPERATION);

	// A bitmap of colour indices, through the index maps
	C(glPixelMapfv, 0x0C72, 2, floats({0.0f, 1.0f}));		// GL_PIXEL_MAP_I_TO_R
	C(glPixelMapfv, 0x0C73, 2, floats({0.0f, 0.5f}));		// I_TO_G
	C(glPixelMapfv, 0x0C74, 2, floats({1.0f, 0.0f}));		// I_TO_B
	C(glPixelMapfv, 0x0C75, 2, floats({1.0f, 1.0f}));		// I_TO_A
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 8, 1, 0, 0x1900, 0x1A00, bytes({0x40}));
	expect_error("a bitmap of colour indices as a texture image", 0);
	check("its bits through the index maps", tex_get(GL_TEXTURE_2D, GL_RGBA, 0) == 0x0000ffff && (tex_get(GL_TEXTURE_2D, GL_RGBA, 1) | 0x00ff0000) == 0xffff00ff);

	// Bytes swapped
	C(glPixelStorei, 0x0CF0, 1);							// GL_UNPACK_SWAP_BYTES
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, 0x1403, bytes({0xfe, 0xff, 0x7f, 0x80, 0x3f, 0x40, 0xfe, 0xff}));
	expect_error("a texture image with GL_UNPACK_SWAP_BYTES", 0);
	check("unsigned shorts, swapped", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xff8040ff);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, 0x8363, bytes({0x1f, 0xf8}));	// 0xf81f: red and blue
	check("a packed pixel, swapped", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xff00ffff);
	C(glPixelStorei, 0x0CF0, 0);
	C(glPixelStorei, 0x0D00, 1);							// GL_PACK_SWAP_BYTES
	C(glGetTexImage, GL_TEXTURE_2D, 0, GL_RGB, 0x8363, scratch + 256);
	check("a packed pixel swapped on the way out", ReadMacInt16(scratch + 256) == 0x1ff8);
	C(glPixelStorei, 0x0D00, 0);

	// Signed components (table 2.6)
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, 0x1400, bytes({127, 0x80, 63, 127}));
	check("signed bytes: 127 is 1, a negative one 0, 63 a half", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xff007fff);

	// Luminance and intensity
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_LUMINANCE, 1, 1, 0, 0x1904, 0x1401, bytes({200}));	// GL_GREEN
	check("a luminance texture keeps the red of an image, and a green image has none", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0x000000ff);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_LUMINANCE, 1, 1, 0, GL_RGBA, 0x1401, bytes({200, 100, 50, 25}));
	check("glGetTexImage: luminance is red, alpha 1", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xc80000ff);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_INTENSITY, 1, 1, 0, GL_RGBA, 0x1401, bytes({200, 100, 50, 25}));
	check("glGetTexImage: intensity is red, alpha 1", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xc80000ff);
	// No pixel transfer on the way out of a texture (6.1.4): scale, bias
	// and the colour maps leave the image as it is; the pack modes apply
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, 0x1401, bytes({200, 100, 50, 255}));
	C(glPixelTransferf, 0x0D14, 0.5f);		// GL_RED_SCALE
	C(glPixelTransferf, 0x0D19, 0.25f);		// GL_GREEN_BIAS
	C(glPixelTransferf, 0x0D1C, 0.0f);		// GL_ALPHA_SCALE
	check("glGetTexImage: no scale or bias", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xc86432ff);
	C(glPixelTransferf, 0x0D14, 1.0f);
	C(glPixelTransferf, 0x0D19, 0.0f);
	C(glPixelTransferf, 0x0D1C, 1.0f);
	C(glPixelMapfv, 0x0C76, 2, floats({1, 0}));	// GL_PIXEL_MAP_R_TO_R
	C(glPixelTransferi, 0x0D10, 1);			// GL_MAP_COLOR
	check("glGetTexImage: no colour maps", tex_get(GL_TEXTURE_2D, GL_RGBA) == 0xc86432ff);
	C(glPixelTransferi, 0x0D10, 0);
	C(glPixelTransferf, 0x0D14, 0.5f);
	C(glPixelStorei, 0x0D00, 1);			// GL_PACK_SWAP_BYTES
	C(glGetTexImage, GL_TEXTURE_2D, 0, GL_RGBA, 0x1403, scratch + 256);	// GL_UNSIGNED_SHORT
	check("glGetTexImage: the pack modes apply", ReadMacInt32(scratch + 256) == 0xc8c86464);
	C(glPixelStorei, 0x0D00, 0);
	C(glPixelTransferf, 0x0D14, 1.0f);
	expect_error("no error from them", 0);
	C(glGetTexImage, GL_TEXTURE_2D, 0, 0x1900, 0x1401, scratch);
	expect_error("glGetTexImage of colour indices: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glGetTexImage, GL_TEXTURE_2D, -1, GL_RGBA, 0x1401, scratch);
	expect_error("glGetTexImage of a level below 0: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glGetTexImage, 0x8064, 0, GL_RGBA, 0x1401, scratch);
	expect_error("glGetTexImage of a proxy: GL_INVALID_ENUM", GL_INVALID_ENUM);

	// glTexSubImage
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 1, GL_RGBA, 0x1401, 0);	// 2 by 2 inside a border
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, -1, -1, 4, 4, GL_RGBA, 0x1401, 0);
	expect_error("glTexSubImage over the border too", 0);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 2, 2, 2, 2, GL_RGBA, 0x1401, 0);
	expect_error("past the border's far edge: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, 1, 1, 0x1900, 0x1401, bytes({1}));
	expect_error("glTexSubImage of colour indices", 0);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, 1, 1, 0x1901, 0x1401, bytes({1}));
	expect_error("glTexSubImage of stencil values: GL_INVALID_ENUM", GL_INVALID_ENUM);

	// A 1D texture with a border, read back whole
	C(glTexImage1D, GL_TEXTURE_1D, 0, GL_RGBA, 4, 1, GL_RGBA, 0x1401, px);
	expect_error("a 1D texture with a border", 0);
	check("glGetTexImage gives the border's texels too", tex_get(GL_TEXTURE_1D, GL_RGBA, 0) == 0xff804020
		&& tex_get(GL_TEXTURE_1D, GL_RGBA, 1) == 0x01020304 && tex_get(GL_TEXTURE_1D, GL_RGBA, 3) == 0x090a0b0c);

	// glCopyTexImage
	clear_to(0.2f, 0.4f, 0.6f, 1.0f);
	C(glReadBuffer, GL_BACK);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_INTENSITY, 0, 0, 2, 2, 0);
	expect_error("glCopyTexImage2D with GL_INTENSITY", 0);
	check("the intensity is the red", (tex_get(GL_TEXTURE_2D, GL_RGBA) | 0x01000000) == 0x330000ff);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_LUMINANCE, 0, 0, 2, 2, 0);
	check("a copied luminance is the red, not a sum", (tex_get(GL_TEXTURE_2D, GL_RGBA) | 0x01000000) == 0x330000ff);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, 4, 0, 0, 2, 2, 0);
	expect_error("glCopyTexImage2D with 4 as the internal format: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCopyTexImage2D, 0x8064, 0, GL_RGBA, 0, 0, 2, 2, 0);
	expect_error("glCopyTexImage2D of a proxy: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 2, 2, 2);
	expect_error("glCopyTexImage2D with a border of 2: GL_INVALID_VALUE", GL_INVALID_VALUE);

	// Completeness (3.8.7)
	group = "texture completeness";
	fresh();
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const uint32 red = bytes({255, 0, 0, 255,  255, 0, 0, 255,  255, 0, 0, 255,  255, 0, 0, 255});
	C(glBindTexture, GL_TEXTURE_2D, 3);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, 0x1401, red);
	C(glTexEnvi, 0x2300, 0x2200, 0x1E01);		// GL_REPLACE
	C(glEnable, GL_TEXTURE_2D);
	fill(1, 1, 1, 1);
	expect_pixel("a mipmap filter and no level 1: the unit is off", 20, 20, 0xffffff);
	C(glTexParameteri, GL_TEXTURE_2D, 0x2801, 0x2601);
	fill(1, 1, 1, 1);
	expect_pixel("GL_LINEAR needs level 0 only", 20, 20, 0xff0000);
	C(glTexParameteri, GL_TEXTURE_2D, 0x2801, 0x2703);
	C(glTexImage2D, GL_TEXTURE_2D, 1, GL_RGBA, 1, 1, 0, GL_RGBA, 0x1401, red);
	fill(1, 1, 1, 1);
	expect_pixel("with level 1 the texture is complete", 20, 20, 0xff0000);
	expect_error("completeness", 0);

	group = "stencil and depth images";
	fresh();
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glPixelStorei, 0x0D05, 1);
	C(glClearStencil, 0xff);
	C(glStencilMask, 0xf0);
	C(glClear, GL_STENCIL_BUFFER_BIT);
	C(glReadPixels, 0, 0, 1, 1, 0x1901, 0x1401, scratch);
	check("glClear of the stencil buffer writes under glStencilMask", ReadMacInt8(scratch) == 0xf0);
	C(glStencilMask, 0x0f);
	C(glRasterPos2f, -1.0f, -1.0f);
	C(glDrawPixels, 1, 1, 0x1901, 0x1401, bytes({0x05}));
	C(glReadPixels, 0, 0, 2, 1, 0x1901, 0x1401, scratch);
	check("glDrawPixels of stencil values writes under glStencilMask", ReadMacInt8(scratch) == 0xf5 && ReadMacInt8(scratch + 1) == 0xf0);
	WriteMacInt8(scratch, 0);
	C(glReadPixels, 0, 0, 8, 1, 0x1901, 0x1A00, scratch);
	expect_error("glReadPixels of stencil values as a bitmap", 0);
	check("each value's lowest bit", ReadMacInt8(scratch) == 0x80);
	C(glReadPixels, 0, 0, 8, 1, GL_RGBA, 0x1A00, scratch);
	expect_error("glReadPixels of colours as a bitmap: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glReadPixels, 0, 0, 1, 1, 0x1900, 0x1401, scratch);
	expect_error("glReadPixels of colour indices: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	clear_to(0, 0, 0, 0);
	C(glColor4f, 1.0f, 0.5f, 0.0f, 1.0f);
	C(glRasterPos2f, 0.0f, 0.0f);
	C(glDrawPixels, 1, 1, 0x1902, GL_FLOAT, floats({0.25f}));
	expect_pixel("glDrawPixels of depths draws in the raster colour", 32, 24, 0xff8000);
	C(glDisable, GL_DEPTH_TEST);
	C(glDrawPixels, 1, 1, GL_RGBA, GL_FLOAT, floats({0.5f, 0.25f, 0.75f, 1.0f}));
	expect_pixel("a float component is the nearest of its 8 bits", 32, 24, 0x8040bf, false, 0);
	C(glPixelMapfv, 0x0C76, 4, floats({0.0f, 0.2f, 0.6f, 1.0f}));	// GL_PIXEL_MAP_R_TO_R
	C(glPixelTransferi, 0x0D10, 1);									// GL_MAP_COLOR
	C(glDrawPixels, 1, 1, GL_RGBA, GL_FLOAT, floats({0.2f, 0.0f, 0.0f, 1.0f}));
	expect_pixel("a colour's entry in a map is the nearest of the size less one", 32, 24, 0x330000, false, 0);
	C(glPixelTransferi, 0x0D10, 0);
	C(glPixelMapfv, 0x0C70, 3, floats({0, 1, 2}));
	expect_error("glPixelMap: an index map of 3 entries: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glPixelMapfv, 0x0C76, 0, floats({0}));
	expect_error("glPixelMap: a map of no entries: GL_INVALID_VALUE", GL_INVALID_VALUE);
	fresh(true, false);
	C(glDrawPixels, 1, 1, 0x1901, 0x1401, bytes({1}));
	expect_error("glDrawPixels of stencil values with no stencil buffer: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glReadPixels, 0, 0, 1, 1, 0x1901, 0x1401, scratch);
	expect_error("glReadPixels the same", GL_INVALID_OPERATION);
	C(glCopyPixels, 0, 0, 1, 1, 0x1802);
	expect_error("glCopyPixels the same", GL_INVALID_OPERATION);
}

// --- The errors the specification names, call by call ---

static void error_cases()
{
	group = "errors";
	fresh();
#define E(want, name, ...) do { C(name, ##__VA_ARGS__); expect_error(#name "(" #__VA_ARGS__ ")", want); } while (0)
	const uint32 V = GL_INVALID_VALUE, N = GL_INVALID_ENUM, O = GL_INVALID_OPERATION;
	const uint32 OVER = 0x0503, UNDER = 0x0504;
	// 2.6: glBegin and glEnd
	C(glBegin, GL_TRIANGLES);
	C(glBegin, GL_TRIANGLES);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glGetIntegerv, 0x0BA0, scratch);
	C(glEnd);
	expect_error("glBegin, glClear and glGet inside glBegin: GL_INVALID_OPERATION", O);
	E(O, glEnd);
	// 2.8: vertex arrays
	E(V, glVertexPointer, 5, GL_FLOAT, 0, scratch);
	E(V, glVertexPointer, 3, GL_FLOAT, -1, scratch);
	E(N, glVertexPointer, 3, 0x1401, 0, scratch);
	E(V, glColorPointer, 2, GL_FLOAT, 0, scratch);
	E(V, glTexCoordPointer, 5, GL_FLOAT, 0, scratch);
	E(N, glNormalPointer, 0x1401, 0, scratch);
	E(V, glNormalPointer, GL_FLOAT, -4, scratch);
	E(V, glEdgeFlagPointer, -1, scratch);
	E(N, glEnableClientState, 0x0BAD);
	E(V, glDrawArrays, GL_TRIANGLES, 0, -1);
	E(N, glDrawArrays, 0x0BAD, 0, 3);
	E(N, glDrawElements, GL_TRIANGLES, 3, GL_FLOAT, scratch);
	E(V, glDrawElements, GL_TRIANGLES, -3, 0x1401, scratch);
	E(N, glInterleavedArrays, 0x0BAD, 0, scratch);
	E(V, glInterleavedArrays, 0x2A20, -1, scratch);
	// 2.10: transformations
	E(V, glViewport, 0, 0, -1, 1);
	E(V, glFrustum, -1.0, 1.0, -1.0, 1.0, 0.0, 10.0);
	E(V, glFrustum, -1.0, 1.0, -1.0, 1.0, 1.0, -10.0);
	E(V, glFrustum, 1.0, 1.0, -1.0, 1.0, 1.0, 10.0);
	E(V, glFrustum, -1.0, 1.0, -1.0, 1.0, 5.0, 5.0);
	E(V, glOrtho, 1.0, 1.0, -1.0, 1.0, 1.0, 10.0);
	E(V, glOrtho, -1.0, 1.0, -1.0, 1.0, 3.0, 3.0);
	E(N, glMatrixMode, 0x0BAD);
	E(UNDER, glPopMatrix);
	const int deep = get_int(0x0D36);					// GL_MAX_MODELVIEW_STACK_DEPTH
	for (int i = 0; i < deep - 1; i++)
		C(glPushMatrix);
	expect_error("the matrix stack filled", 0);
	E(OVER, glPushMatrix);
	for (int i = 0; i < deep - 1; i++)
		C(glPopMatrix);
	expect_error("and emptied", 0);
	E(N, glTexGeni, 0x2002, 0x2500, 0x2402);			// GL_R with GL_SPHERE_MAP
	E(N, glTexGeni, 0x2003, 0x2500, 0x2402);
	E(N, glTexGeni, 0x2000, 0x2500, 0x0BAD);
	E(N, glTexGeni, 0x0BAD, 0x2500, 0x2400);
	E(N, glClipPlane, 0x3006, scratch);
	E(N, glGetClipPlane, 0x3006, scratch);
	// 2.13: lighting
	E(N, glLightf, 0x4000, 0x1200, 1.0f);				// A colour as one value
	E(N, glLightf, 0x4008, 0x1206, 45.0f);				// No such light
	E(V, glLightf, 0x4000, 0x1206, 100.0f);
	E(V, glLightf, 0x4000, 0x1207, -1.0f);
	E(V, glLightf, 0x4000, 0x1205, -1.0f);
	E(N, glMaterialf, GL_FRONT, 0x1200, 1.0f);
	E(N, glMaterialf, 0x0BAD, 0x1601, 1.0f);
	E(V, glMaterialf, GL_FRONT, 0x1601, -1.0f);
	E(N, glLightModelf, 0x0B53, 1.0f);
	E(N, glLightModeli, 0x0BAD, 1);
	E(N, glColorMaterial, GL_FRONT, 0x1601);
	E(N, glColorMaterial, 0x0BAD, 0x1200);
	E(N, glShadeModel, 0x0BAD);
	E(N, glGetLightfv, 0x4008, 0x1200, scratch);
	E(N, glGetLightfv, 0x4000, 0x0BAD, scratch);
	E(N, glGetMaterialfv, 0x0408, 0x1200, scratch);		// GL_FRONT_AND_BACK is no face to ask about
	E(N, glGetMaterialfv, GL_FRONT, 0x0BAD, scratch);
	// 3.3 to 3.5: points, lines and polygons
	E(V, glPointSize, 0.0f);
	E(V, glPointSize, -1.0f);
	E(V, glLineWidth, 0.0f);
	E(N, glCullFace, 0x0BAD);
	E(N, glFrontFace, 0x0BAD);
	E(N, glPolygonMode, GL_FRONT, 0x0BAD);
	E(N, glPolygonMode, 0x0BAD, 0x1B01);
	// 3.6: pixel rectangles
	E(N, glPixelStorei, 0x0BAD, 1);
	E(V, glPixelStorei, GL_UNPACK_ALIGNMENT, 3);
	E(V, glPixelStorei, 0x0CF2, -1);					// GL_UNPACK_ROW_LENGTH
	E(V, glPixelStorei, 0x0CF3, -1);
	E(V, glPixelStorei, 0x0CF4, -1);
	E(N, glPixelTransferf, 0x0BAD, 1.0f);
	E(N, glPixelMapfv, 0x0BAD, 1, scratch);
	E(V, glPixelMapfv, 0x0C76, 100000, scratch);
	E(V, glPixelMapfv, 0x0C76, -1, scratch);
	E(N, glGetPixelMapfv, 0x0BAD, scratch);
	C(glRasterPos2f, 0.0f, 0.0f);
	E(V, glDrawPixels, -1, 1, GL_RGBA, 0x1401, scratch);
	E(N, glDrawPixels, 1, 1, GL_RGBA, 0x1A00, scratch);
	E(N, glDrawPixels, 1, 1, GL_RGBA, 0x0BAD, scratch);
	E(N, glDrawPixels, 1, 1, 0x0BAD, 0x1401, scratch);
	E(O, glDrawPixels, 1, 1, GL_RGBA, 0x8363, scratch);
	E(O, glDrawPixels, 1, 1, GL_RGB, 0x8033, scratch);	// GL_UNSIGNED_SHORT_4_4_4_4
	E(V, glBitmap, -1, 1, 0.0f, 0.0f, 0.0f, 0.0f, scratch);
	E(V, glReadPixels, 0, 0, -1, 1, GL_RGBA, 0x1401, scratch);
	E(N, glReadPixels, 0, 0, 1, 1, 0x0BAD, 0x1401, scratch);
	E(N, glReadPixels, 0, 0, 1, 1, GL_RGBA, 0x0BAD, scratch);
	E(O, glReadPixels, 0, 0, 1, 1, GL_RGBA, 0x8363, scratch);
	E(V, glCopyPixels, 0, 0, -1, 1, 0x1800);
	E(N, glCopyPixels, 0, 0, 1, 1, 0x0BAD);
	// 3.8: texturing
	E(N, glTexImage2D, 0x0BAD, 0, GL_RGBA, 2, 2, 0, GL_RGBA, 0x1401, 0);
	E(N, glTexImage1D, GL_TEXTURE_2D, 0, GL_RGBA, 2, 0, GL_RGBA, 0x1401, 0);
	E(V, glTexImage1D, GL_TEXTURE_1D, 0, GL_RGBA, 3, 0, GL_RGBA, 0x1401, 0);
	E(V, glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 4096, 4096, 0, GL_RGBA, 0x1401, 0);
	E(V, glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, -2, 2, 0, GL_RGBA, 0x1401, 0);
	E(V, glTexImage2D, GL_TEXTURE_2D, 99, GL_RGBA, 2, 2, 0, GL_RGBA, 0x1401, 0);
	E(N, glTexSubImage2D, 0x0BAD, 0, 0, 0, 1, 1, GL_RGBA, 0x1401, 0);
	E(V, glTexSubImage2D, GL_TEXTURE_2D, -1, 0, 0, 1, 1, GL_RGBA, 0x1401, 0);
	E(V, glCopyTexSubImage2D, GL_TEXTURE_2D, -1, 0, 0, 0, 0, 1, 1);
	E(N, glCopyTexSubImage2D, 0x0BAD, 0, 0, 0, 0, 0, 1, 1);
	E(N, glTexParameteri, GL_TEXTURE_2D, 0x0BAD, 0);
	E(N, glTexParameteri, 0x0BAD, 0x2801, 0x2600);
	E(N, glTexParameteri, GL_TEXTURE_2D, 0x2801, 0x0BAD);
	E(N, glTexParameteri, GL_TEXTURE_2D, 0x2800, 0x2700);	// A mipmap filter to magnify with
	E(N, glTexParameteri, GL_TEXTURE_2D, 0x2802, 0x0BAD);
	E(N, glGetTexParameteriv, 0x8064, 0x2801, scratch);		// Of a proxy
	E(N, glGetTexParameteriv, GL_TEXTURE_2D, 0x0BAD, scratch);
	E(N, glGetTexParameterfv, 0x8064, 0x8066, scratch);		// A proxy's priority
	E(N, glTexParameteri, 0x8064, 0x2801, 0x2600);
	C(glGetTexParameteriv, GL_TEXTURE_2D, 0x8067, scratch);	// GL_TEXTURE_RESIDENT
	check("a texture is resident", ReadMacInt32(scratch) == 1);
	E(V, glGetTexLevelParameteriv, GL_TEXTURE_2D, -1, 0x1000, scratch);
	E(V, glGetTexLevelParameteriv, GL_TEXTURE_2D, 99, 0x1000, scratch);
	E(N, glGetTexLevelParameteriv, GL_TEXTURE_2D, 0, 0x0BAD, scratch);
	E(N, glGetTexLevelParameteriv, 0x0BAD, 0, 0x1000, scratch);
	E(N, glTexEnvi, 0x0BAD, 0x2200, GL_MODULATE);
	E(N, glTexEnvi, 0x2300, 0x0BAD, GL_MODULATE);
	E(N, glTexEnvi, 0x2300, 0x2200, 0x0BAD);
	E(N, glGetTexEnviv, 0x2300, 0x0BAD, scratch);
	E(N, glGetTexGeniv, 0x2000, 0x0BAD, scratch);
	E(N, glBindTexture, 0x0BAD, 1);
	C(glBindTexture, GL_TEXTURE_2D, 31);
	E(O, glBindTexture, GL_TEXTURE_1D, 31);
	E(V, glGenTextures, -1, scratch);
	E(V, glDeleteTextures, -1, scratch);
	E(V, glPrioritizeTextures, -1, scratch, scratch);
	WriteMacInt32(scratch, 0);
	check("glAreTexturesResident of the name 0 answers false", C(glAreTexturesResident, 1, scratch, scratch + 8) == 0);
	C(glGetError);
	C(glBindTexture, GL_TEXTURE_2D, 41);
	C(glBindTexture, GL_TEXTURE_2D, 0);
	WriteMacInt32(scratch, 41);
	WriteMacInt8(scratch + 8, 0x55);
	check("glAreTexturesResident of a texture answers true and writes nothing",
		C(glAreTexturesResident, 1, scratch, scratch + 8) == 1 && ReadMacInt8(scratch + 8) == 0x55);
	WriteMacInt32(scratch, 0);
	C(glAreTexturesResident, 1, scratch, scratch + 8);
	expect_error("and is GL_INVALID_VALUE", V);
	E(V, glAreTexturesResident, -1, scratch, scratch + 8);
	E(N, glActiveTextureARB, 0x84C0 + 2);
	E(N, glClientActiveTextureARB, 0x84C0 + 2);
	E(N, glActiveTextureARB, 0);
	// 3.10 and chapter 4: fog and the fragment operations
	E(N, glFogi, 0x0B65, 0x0BAD);
	E(N, glFogf, 0x0BAD, 1.0f);
	E(V, glScissor, 0, 0, -1, 1);
	E(N, glAlphaFunc, 0x0BAD, 0.5f);
	E(N, glStencilFunc, 0x0BAD, 0, 0xff);
	E(N, glStencilOp, 0x0BAD, GL_KEEP, GL_KEEP);
	E(N, glStencilOp, GL_KEEP, 0x0BAD, GL_KEEP);
	E(N, glStencilOp, GL_KEEP, GL_KEEP, 0x0BAD);
	E(N, glDepthFunc, 0x0BAD);
	E(N, glBlendFunc, 0x0BAD, GL_ONE);
	E(N, glBlendFunc, GL_ONE, 0x0BAD);
	E(N, glLogicOp, 0x0BAD);
	E(N, glDrawBuffer, 0x0BAD);
	E(O, glDrawBuffer, 0x0401);							// GL_FRONT_RIGHT: there is none
	E(N, glReadBuffer, 0x0BAD);
	E(O, glReadBuffer, 0x0403);
	E(N, glReadBuffer, 0x0408);							// GL_FRONT_AND_BACK names two
	E(V, glClear, 0x10000000);
	E(N, glHint, 0x0BAD, 0x1100);
	E(N, glHint, 0x0C54, 0x0BAD);
	E(N, glEnable, 0x0BAD);
	E(N, glDisable, 0x0BAD);
	E(N, glIsEnabled, 0x0BAD);
	E(N, glRenderMode, 0x0BAD);
	// 5.1: evaluators
	const uint32 pts = floats({0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3});
	E(N, glMap1f, 0x0BAD, 0.0f, 1.0f, 3, 2, pts);
	E(V, glMap1f, 0x0D97, 0.0f, 1.0f, 3, 0, pts);
	E(V, glMap1f, 0x0D97, 0.0f, 1.0f, 3, 99, pts);
	E(V, glMap1f, 0x0D97, 0.0f, 1.0f, 2, 2, pts);
	E(V, glMap1f, 0x0D97, 1.0f, 1.0f, 3, 2, pts);
	E(V, glMap2f, 0x0DB7, 0.0f, 1.0f, 3, 2, 0.0f, 1.0f, 6, 0, pts);
	E(V, glMap2f, 0x0DB7, 0.0f, 1.0f, 2, 2, 0.0f, 1.0f, 6, 2, pts);
	E(V, glMap2f, 0x0DB7, 0.0f, 1.0f, 3, 2, 2.0f, 2.0f, 6, 2, pts);
	E(V, glMapGrid1f, 0, 0.0f, 1.0f);
	E(V, glMapGrid2f, 1, 0.0f, 1.0f, 0, 0.0f, 1.0f);
	E(N, glEvalMesh1, 0x0BAD, 0, 1);
	E(N, glEvalMesh2, 0x0BAD, 0, 1, 0, 1);
	E(N, glGetMapfv, 0x0BAD, 0x0A00, scratch);
	E(N, glGetMapfv, 0x0D97, 0x0BAD, scratch);
	C(glActiveTextureARB, 0x84C1);
	E(O, glMap1f, 0x0D97, 0.0f, 1.0f, 3, 2, pts);
	E(O, glMap2f, 0x0DB7, 0.0f, 1.0f, 3, 2, 0.0f, 1.0f, 6, 2, pts);
	C(glActiveTextureARB, 0x84C0);
	// 5.2 and 5.3: selection and feedback
	E(O, glRenderMode, 0x1C02);
	E(O, glRenderMode, 0x1C01);
	E(V, glSelectBuffer, -1, scratch);
	E(V, glFeedbackBuffer, -1, 0x0600, scratch);
	E(N, glFeedbackBuffer, 16, 0x0BAD, scratch);
	C(glSelectBuffer, 16, scratch + 512);
	C(glRenderMode, 0x1C02);
	E(O, glSelectBuffer, 16, scratch + 512);
	E(O, glLoadName, 1);
	E(UNDER, glPopName);
	for (int i = 0; i < 64; i++)
		C(glPushName, i);
	expect_error("64 names pushed", 0);
	for (int i = 0; i < 200; i++)
		C(glPushName, i);
	expect_error("glPushName on a full stack: GL_STACK_OVERFLOW", OVER);
	C(glRenderMode, 0x1C00);
	C(glFeedbackBuffer, 16, 0x0600, scratch + 512);
	C(glRenderMode, 0x1C01);
	E(O, glFeedbackBuffer, 16, 0x0600, scratch + 512);
	C(glRenderMode, 0x1C00);
	// 5.4: display lists
	E(V, glNewList, 0, 0x1300);
	E(N, glNewList, 1, 0x0BAD);
	E(O, glEndList);
	E(V, glCallList, 0);
	C(glNewList, 1, 0x1300);
	E(O, glNewList, 2, 0x1300);
	C(glGenLists, 1);							// These are not put into a list: they run at once
	C(glIsList, 1);
	expect_error("glGenLists and glIsList while a list is made", 0);
	C(glEndList);
	expect_error("the list ends", 0);
	E(V, glGenLists, -1);
	E(V, glDeleteLists, 1, -1);
	E(V, glCallLists, -1, 0x1401, scratch);
	E(N, glCallLists, 1, 0x0BAD, scratch);
	// 6.1: state
	E(N, glGetIntegerv, 0x0BAD, scratch);
	E(N, glGetFloatv, 0x0BAD, scratch);
	E(N, glGetBooleanv, 0x0BAD, scratch);
	E(N, glGetDoublev, 0x0BAD, scratch);
	E(N, glGetPointerv, 0x0BAD, scratch);
	E(UNDER, glPopAttrib);
	E(UNDER, glPopClientAttrib);
	for (int i = 0; i < 16; i++)
		C(glPushAttrib, 0xfffff);
	expect_error("16 attribute groups pushed", 0);
	for (int i = 0; i < 64; i++)
		C(glPushAttrib, 0xfffff);
	expect_error("glPushAttrib on a full stack: GL_STACK_OVERFLOW", OVER);
	for (int i = 0; i < 16; i++)
		C(glPushClientAttrib, 0xffffffff);
	expect_error("16 client attribute groups pushed", 0);
	for (int i = 0; i < 64; i++)
		C(glPushClientAttrib, 0xffffffff);
	expect_error("glPushClientAttrib on a full stack: GL_STACK_OVERFLOW", OVER);
#undef E
}

// --- Very many vertices in one glBegin (gl_vertex.cpp, draw_part) ---

// One scene of a mode in a setting: the picture, then what feedback and
// selection give of the same vertices
struct PartsResult {
	std::vector<uint32> picture, feedback, selection;
	bool operator==(const PartsResult &o) const { return picture == o.picture && feedback == o.feedback && selection == o.selection; }
};

static void parts_vertices(uint32 mode, int count)
{
	uint32 seed = 12345 + mode;
	auto rnd = [&seed]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / (float)(1 << 24); };
	C(glBegin, mode);
	for (int i = 0; i < count; i++) {
		C(glColor4f, 0.02f + 0.1f * rnd(), 0.02f + 0.1f * rnd(), 0.02f + 0.1f * rnd(), 1.0f);
		C(glNormal3f, rnd() - 0.5f, rnd() - 0.5f, 1.0f);
		C(glTexCoord2f, rnd(), rnd());
		if (i % 7 == 3)
			C(glEdgeFlag, 0);
		if (i % 7 == 5)
			C(glEdgeFlag, 1);
		// A polygon is to be convex: round a circle. The others anywhere, some of them off the window.
		if (mode == GL_POLYGON)
			C(glVertex3f, 0.9f * cosf(i * 6.2832f / count), 0.9f * sinf(i * 6.2832f / count), rnd() - 0.5f);
		else
			C(glVertex3f, 2.4f * rnd() - 1.2f, 2.4f * rnd() - 1.2f, rnd() - 0.5f);
	}
	C(glEnd);
}

static PartsResult parts_scene(uint32 mode, int setting, size_t most, int count)
{
	prim_most = most;
	fresh();								// A new context: its vertices' room is made at the first of them
	clear_to(0, 0, 0, 0);
	C(glEnable, 0x0BE2);					// GL_BLEND, one and one: a triangle left out or drawn twice shows
	C(glBlendFunc, 1, 1);
	switch (setting) {
	case 1:									// Flat and lit on both sides
		C(glShadeModel, 0x1D00);
		C(glEnable, 0x0B50);
		C(glEnable, 0x4000);
		C(glLightModeli, 0x0B52, 1);		// GL_LIGHT_MODEL_TWO_SIDE
		C(glEnable, 0x0B57);				// GL_COLOR_MATERIAL
		break;
	case 2:									// Stippled wide lines, and polygons as lines
		C(glLineStipple, 3, 0xf0cc);
		C(glEnable, 0x0B24);
		C(glLineWidth, 3.0f);
		C(glPolygonMode, 0x0408, 0x1B01);
		break;
	case 3:									// Culled, flat, with points of a size
		C(glEnable, 0x0B44);
		C(glShadeModel, 0x1D00);
		C(glPointSize, 3.0f);
		break;
	case 4:									// Antialiased lines and points, stippled
		C(glEnable, 0x0B20);
		C(glEnable, 0x0B10);
		C(glLineStipple, 2, 0x0f33);
		C(glEnable, 0x0B24);
		break;
	}
	PartsResult r;
	parts_vertices(mode, count);
	r.picture.resize(W * H);
	ContextRead(ctx, &r.picture[0]);
	const uint32 words = 200000;
	static uint32 buf = 0;
	if (!buf)
		buf = alloc(words * 4);
	C(glFeedbackBuffer, (int)words, 0x0603, buf);	// GL_3D_COLOR_TEXTURE
	C(glRenderMode, 0x1C01);
	parts_vertices(mode, count);
	const int got = (int)C(glRenderMode, 0x1C00);
	r.feedback.push_back((uint32)got);
	for (int i = 0; i < got; i++)
		r.feedback.push_back(ReadMacInt32(buf + 4 * i));
	C(glSelectBuffer, 64, buf);
	C(glRenderMode, 0x1C02);
	C(glInitNames);
	C(glPushName, 7);
	parts_vertices(mode, count);
	const int hits = (int)C(glRenderMode, 0x1C00);
	r.selection.push_back((uint32)hits);
	for (int i = 0; i < 4; i++)
		r.selection.push_back(ReadMacInt32(buf + 4 * i));
	r.feedback.push_back(error());
	return r;
}

static void parts_cases()
{
	group = "many vertices";
	const size_t was = prim_most;
	static const char *const modes[10] = {"points", "lines", "a line loop", "a line strip", "triangles", "a triangle strip",
		"a triangle fan", "quads", "a quad strip", "a polygon"};
	static const size_t mosts[] = {8, 9, 10, 11, 12, 13, 16, 60};
	for (uint32 mode = 0; mode < 10; mode++)
		for (int setting = 0; setting < 5; setting++)
			for (int count = 61; count <= 62; count++) {
				const PartsResult whole = parts_scene(mode, setting, 1 << 16, count);
				bool lit = false;
				for (size_t i = 0; i < whole.picture.size(); i++)
					lit = lit || (whole.picture[i] & 0xffffff);
				bool same = true;
				for (size_t m = 0; m < sizeof(mosts) / sizeof(mosts[0]); m++)
					if (!(parts_scene(mode, setting, mosts[m], count) == whole)) {
						printf("      (room for %d vertices)\n", (int)mosts[m]);
						same = false;
					}
				char what[160];
				snprintf(what, sizeof(what), "%s of %d vertices, setting %d: drawn in parts as whole (picture, feedback, selection)",
					modes[mode], count, setting);
				check(what, same && (lit || setting == 3) && whole.feedback[0] > 0 && whole.feedback.back() == 0);
			}

	// glDrawArrays and glDrawElements of very many vertices go the same way
	{
		const int count = 62;
		const uint32 xy = alloc(count * 8), rgb = alloc(count * 12), idx = alloc(count * 2);
		uint32 seed = 99;
		auto rnd = [&seed]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / (float)(1 << 24); };
		for (int i = 0; i < count; i++) {
			put_float(xy + 8 * i, 2.4f * rnd() - 1.2f);
			put_float(xy + 8 * i + 4, 2.4f * rnd() - 1.2f);
			for (int k = 0; k < 3; k++)
				put_float(rgb + 12 * i + 4 * k, 0.02f + 0.1f * rnd());
			WriteMacInt16(idx + 2 * i, (uint16)((i * 37) % count));
		}
		const size_t arrays_was = array_most;
		for (uint32 mode = 0; mode < 9; mode++)
			for (int elements = 0; elements < 2; elements++) {
				std::vector<uint32> whole;
				bool same = true, lit = false;
				static const size_t rooms[] = {1 << 16, 8, 9, 13};
				for (size_t m = 0; m < 4; m++) {
					prim_most = rooms[m];
					array_most = m ? 16 : 1 << 16;
					fresh();
					clear_to(0, 0, 0, 0);
					C(glEnable, 0x0BE2);
					C(glBlendFunc, 1, 1);
					C(glLineStipple, 3, 0xf0cc);
					C(glEnable, 0x0B24);
					C(glShadeModel, 0x1D00);
					C(glEnableClientState, 0x8074);		// GL_VERTEX_ARRAY
					C(glEnableClientState, 0x8076);		// GL_COLOR_ARRAY
					C(glVertexPointer, 2, 0x1406, 0, xy);
					C(glColorPointer, 3, 0x1406, 0, rgb);
					if (elements)
						C(glDrawElements, mode, count, 0x1403, idx);
					else
						C(glDrawArrays, mode, 0, count);
					std::vector<uint32> got(W * H);
					ContextRead(ctx, &got[0]);
					got.push_back(error());
					if (m == 0) {
						whole = got;
						for (size_t i = 0; i + 1 < got.size(); i++)
							lit = lit || (got[i] & 0xffffff);
					} else if (got != whole)
						same = false;
				}
				char what[160];
				snprintf(what, sizeof(what), "%s of %s, 62 vertices: drawn in parts as whole", elements ? "glDrawElements" : "glDrawArrays", modes[mode]);
				check(what, same && lit && whole.back() == 0);
			}
		array_most = arrays_was;
	}

	// No memory for a polygon's vertices: GL_OUT_OF_MEMORY, nothing drawn, and the next primitive is
	prim_most = 64;
	fresh();
	clear_to(0, 0, 0, 0);
	C(glColor4f, 1.0f, 0.0f, 0.0f, 1.0f);
	C(glBegin, GL_POLYGON);
	C(glVertex2f, 0.0f, 0.0f);
	new_most = 1 << 20;
	for (int i = 0; i < 40000; i++)
		C(glVertex2f, 0.9f * cosf(i * 6.2832f / 40000), 0.9f * sinf(i * 6.2832f / 40000));
	C(glEnd);
	new_most = (size_t)-1;
	expect_error("a polygon with no memory for its vertices: GL_OUT_OF_MEMORY, once", 0x0505);
	expect_pixel("and it is not drawn", 32, 24, 0x000000);
	C(glBegin, GL_POLYGON);
	for (int i = 0; i < 40000; i++)
		C(glVertex2f, 0.9f * cosf(i * 6.2832f / 40000), 0.9f * sinf(i * 6.2832f / 40000));
	C(glEnd);
	expect_error("the same polygon with memory", 0);
	expect_pixel("is drawn", 32, 24, 0xff0000);
	// No memory for the triangles of what glEnd draws
	prim_most = 1 << 16;
	fresh();
	clear_to(0, 0, 0, 0);
	C(glColor4f, 0.0f, 1.0f, 0.0f, 1.0f);
	C(glBegin, GL_QUADS);
	for (int i = 0; i < 15000; i++) {
		C(glVertex2f, -1.0f, -1.0f); C(glVertex2f, 1.0f, -1.0f); C(glVertex2f, 1.0f, 1.0f); C(glVertex2f, -1.0f, 1.0f);
	}
	new_most = 1 << 20;
	C(glEnd);
	new_most = (size_t)-1;
	expect_error("no memory for a primitive's triangles: GL_OUT_OF_MEMORY", 0x0505);
	C(glRectf, -1.0f, -1.0f, 1.0f, 1.0f);
	expect_error("the next one", 0);
	expect_pixel("is drawn", 32, 24, 0x00ff00);
	prim_most = was;
}

static void run_cases()
{
	parts_cases();
	draw_range_cases();
	blend_cases();
	list_image_cases();
	accum_cases();
	query_cases();
	value_cases();
	range_cases();
	raster_cases();
	image_cases();
	error_cases();
}
