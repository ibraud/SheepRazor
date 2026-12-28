// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// 3D textures: OpenGL 1.2.1, sections 3.6.1, 3.8.1, 3.8.2, 3.8.10, 3.8.11 and 6.1.3.
// Included by test_gl12.cpp.

static void texture3d_state()
{
	check("GL_TEXTURE_3D starts off", C(glIsEnabled, GL_TEXTURE_3D) == 0);
	check_error("glIsEnabled(GL_TEXTURE_3D)", GL_NO_ERROR);
	C(glEnable, GL_TEXTURE_3D);
	check_error("glEnable(GL_TEXTURE_3D)", GL_NO_ERROR);
	check("...and it is on", C(glIsEnabled, GL_TEXTURE_3D) == 1 && get_int(GL_TEXTURE_3D) == 1);
	C(glDisable, GL_TEXTURE_3D);
	check("...and off again", C(glIsEnabled, GL_TEXTURE_3D) == 0);
	check("GL_MAX_3D_TEXTURE_SIZE", get_int(GL_MAX_3D_TEXTURE_SIZE) >= 16);
	check_error("...with no error", GL_NO_ERROR);
	check("GL_TEXTURE_BINDING_3D starts at 0", get_int(GL_TEXTURE_BINDING_3D) == 0);

	const uint32 name = new_texture();
	C(glBindTexture, GL_TEXTURE_3D, name);
	check_error("glBindTexture(GL_TEXTURE_3D)", GL_NO_ERROR);
	check("GL_TEXTURE_BINDING_3D", get_int(GL_TEXTURE_BINDING_3D) == (int)name);
	check("glIsTexture of it", C(glIsTexture, name) == 1);
	C(glBindTexture, GL_TEXTURE_2D, name);
	check_error("a 3D texture bound as a 2D one: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	check("...and the 2D binding stays", get_int(GL_TEXTURE_BINDING_2D) == 0);

	// Parameters: the defaults (table 6.13), and what is set comes back
	check("GL_TEXTURE_WRAP_R starts as GL_REPEAT", tex_int(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R) == GL_REPEAT);
	check("GL_TEXTURE_BASE_LEVEL starts at 0", tex_int(GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL) == 0);
	check("GL_TEXTURE_MAX_LEVEL starts at 1000", tex_int(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL) == 1000);
	check("GL_TEXTURE_MIN_LOD starts at -1000", tex_int(GL_TEXTURE_3D, GL_TEXTURE_MIN_LOD) == -1000);
	check("GL_TEXTURE_MAX_LOD starts at 1000", tex_int(GL_TEXTURE_3D, GL_TEXTURE_MAX_LOD) == 1000);
	check("GL_TEXTURE_MIN_FILTER starts as GL_NEAREST_MIPMAP_LINEAR", tex_int(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER) == GL_NEAREST_MIPMAP_LINEAR);
	check_error("glGetTexParameter of a 3D texture", GL_NO_ERROR);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP);
	check("GL_TEXTURE_WRAP_R set", tex_int(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R) == GL_CLAMP);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE_SGIS);
	check("GL_TEXTURE_WRAP_R as GL_CLAMP_TO_EDGE", tex_int(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R) == GL_CLAMP_TO_EDGE_SGIS);
	check_error("glTexParameter of a 3D texture", GL_NO_ERROR);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_LINEAR);
	check_error("GL_TEXTURE_WRAP_R of GL_LINEAR: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);

	// The attribute stack keeps the binding, the enable and the parameters
	C(glEnable, GL_TEXTURE_3D);
	C(glPushAttrib, 0x00040000);
	C(glDisable, GL_TEXTURE_3D);
	C(glBindTexture, GL_TEXTURE_3D, 0);
	C(glPopAttrib);
	check("glPopAttrib(0x00040000): the 3D enable", C(glIsEnabled, GL_TEXTURE_3D) == 1);
	check("...and the 3D binding", get_int(GL_TEXTURE_BINDING_3D) == (int)name);
	C(glPushAttrib, 0x00040000);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP);
	C(glPopAttrib);
	check("...and GL_TEXTURE_WRAP_R", tex_int(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R) == GL_REPEAT);
	C(glPushAttrib, 0x00002000);
	C(glDisable, GL_TEXTURE_3D);
	C(glPopAttrib);
	check("glPopAttrib(0x00002000): the 3D enable", C(glIsEnabled, GL_TEXTURE_3D) == 1);
	C(glDisable, GL_TEXTURE_3D);

	// Priorities and residence, as for the other textures
	const uint32 names = alloc(8), pri = floats({0.25f});
	WriteMacInt32(names, name);
	C(glBindTexture, GL_TEXTURE_3D, 0);
	C(glPrioritizeTextures, 1, names, pri);
	C(glBindTexture, GL_TEXTURE_3D, name);
	C(glGetTexParameterfv, GL_TEXTURE_3D, GL_TEXTURE_PRIORITY, scratch);
	check("glPrioritizeTextures of a 3D texture", get_float(scratch) == 0.25f);
	check_error("...with no error", GL_NO_ERROR);

	C(glDeleteTextures, 1, names);
	check("glDeleteTextures unbinds it", get_int(GL_TEXTURE_BINDING_3D) == 0);
	check("...and it is no texture", C(glIsTexture, name) == 0);
	check_error("...with no error", GL_NO_ERROR);
}

static void texture3d_images()
{
	const uint32 name = new_texture();
	C(glBindTexture, GL_TEXTURE_3D, name);
	const uint32 image = volume(4, 2, 8, slice_colour);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("glTexImage3D", GL_NO_ERROR);
	check("its width", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_WIDTH) == 4);
	check("its height", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_HEIGHT) == 2);
	check("its depth", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_DEPTH) == 8);
	check("its internal format", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGBA);
	check("its border", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_BORDER) == 0);
	check("a level not given has no depth", level_int(GL_TEXTURE_3D, 1, GL_TEXTURE_DEPTH) == 0);
	check_error("glGetTexLevelParameter of a 3D texture", GL_NO_ERROR);

	// What is wrong with an image (3.8.1)
	C(glTexImage3D, GL_TEXTURE_2D, 0, GL_RGBA, 4, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("glTexImage3D of GL_TEXTURE_2D: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 6, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("a depth of 6: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 2, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("a border of 2: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage3D, GL_TEXTURE_3D, -1, GL_RGBA, 4, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("level -1: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, -8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("a negative depth: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexImage3D, GL_TEXTURE_3D, 0, 0x1234, 4, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("an internal format that is none: GL_INVALID_VALUE", GL_INVALID_VALUE);
	// A format or type that is none: the error glTexImage2D has for it
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 4, 2, 0, 0x1234, GL_UNSIGNED_BYTE, image);
	const uint32 format_error = error();
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 0, 0x1234, GL_UNSIGNED_BYTE, image);
	check_error("a format that is none: glTexImage2D's error", format_error);
	check("...which is one", format_error != GL_NO_ERROR);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 0, GL_RGBA, 0x1234, image);
	check_error("a type that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_BYTE, image);
	check_error("depths are no texture: GL_INVALID_ENUM, as for glTexImage2D (3.8.1)", GL_INVALID_ENUM);
	const int big = get_int(GL_MAX_3D_TEXTURE_SIZE) * 2;
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, big, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	check_error("too wide: GL_INVALID_VALUE", GL_INVALID_VALUE);
	check("...and the level stays", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_WIDTH) == 4);

	// The proxy (3.8.11): what could be made, and zeros with no error for what is too big
	C(glTexImage3D, GL_PROXY_TEXTURE_3D, 0, GL_RGB, 16, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	check_error("glTexImage3D of the proxy", GL_NO_ERROR);
	check("the proxy's width", level_int(GL_PROXY_TEXTURE_3D, 0, GL_TEXTURE_WIDTH) == 16);
	check("the proxy's depth", level_int(GL_PROXY_TEXTURE_3D, 0, GL_TEXTURE_DEPTH) == 4);
	check("the proxy's internal format", level_int(GL_PROXY_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGB);
	C(glTexImage3D, GL_PROXY_TEXTURE_3D, 0, GL_RGB, big, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	check_error("a proxy too wide is no error", GL_NO_ERROR);
	check("...and its width is 0", level_int(GL_PROXY_TEXTURE_3D, 0, GL_TEXTURE_WIDTH) == 0);
	check("...and its depth", level_int(GL_PROXY_TEXTURE_3D, 0, GL_TEXTURE_DEPTH) == 0);
	check("the texture is as it was", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_DEPTH) == 8);

	// glGetTexImage gives the images back, one after another
	const uint32 out = alloc(4 * 2 * 8 * 4 + 64);
	C(glPixelStorei, GL_PACK_ALIGNMENT, 1);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check_error("glGetTexImage of a 3D texture", GL_NO_ERROR);
	check("...gives what glTexImage3D took", memcmp(Mac2HostAddr(out), Mac2HostAddr(image), 4 * 2 * 8 * 4) == 0);
	check("...and no more", ReadMacInt32(out + 4 * 2 * 8 * 4) == 0);

	// GL_PACK_SKIP_IMAGES and GL_PACK_IMAGE_HEIGHT (3.6.1, 6.1.4)
	check("GL_PACK_SKIP_IMAGES starts at 0", get_int(GL_PACK_SKIP_IMAGES) == 0 && get_int(GL_PACK_IMAGE_HEIGHT) == 0);
	check("GL_UNPACK_SKIP_IMAGES starts at 0", get_int(GL_UNPACK_SKIP_IMAGES) == 0 && get_int(GL_UNPACK_IMAGE_HEIGHT) == 0);
	check_error("...with no error", GL_NO_ERROR);
	C(glPixelStorei, GL_PACK_SKIP_IMAGES, -1);
	check_error("GL_PACK_SKIP_IMAGES of -1: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glPixelStorei, GL_UNPACK_IMAGE_HEIGHT, -1);
	check_error("GL_UNPACK_IMAGE_HEIGHT of -1: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glPixelStorei, GL_PACK_SKIP_IMAGES, 1);
	C(glPixelStorei, GL_PACK_IMAGE_HEIGHT, 3);
	check("GL_PACK_SKIP_IMAGES kept", get_int(GL_PACK_SKIP_IMAGES) == 1 && get_int(GL_PACK_IMAGE_HEIGHT) == 3);
	const uint32 out2 = alloc(4 * 3 * 10 * 4);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out2);
	// Image k starts (1 + k) * 3 rows of 16 bytes in; its two rows follow, then a row not written
	bool placed = ReadMacInt32(out2) == 0;
	for (int k = 0; k < 8; k++) {
		const uint32 at = out2 + (1 + k) * 3 * 16;
		placed = placed && ReadMacInt32(at) == slice_colour(0, 0, k) && ReadMacInt32(at + 28) == slice_colour(0, 0, k)
			&& ReadMacInt32(at + 32) == 0;
	}
	check("glGetTexImage with GL_PACK_SKIP_IMAGES and GL_PACK_IMAGE_HEIGHT", placed);
	C(glPixelStorei, GL_PACK_SKIP_IMAGES, 0);
	C(glPixelStorei, GL_PACK_IMAGE_HEIGHT, 0);

	// GL_UNPACK_SKIP_IMAGES and GL_UNPACK_IMAGE_HEIGHT: images 2 and 3 of the
	// picture just made, which is 3 rows an image
	C(glPixelStorei, GL_UNPACK_SKIP_IMAGES, 3);
	C(glPixelStorei, GL_UNPACK_IMAGE_HEIGHT, 3);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, out2);
	check_error("glTexImage3D with GL_UNPACK_SKIP_IMAGES", GL_NO_ERROR);
	C(glPixelStorei, GL_UNPACK_SKIP_IMAGES, 0);
	C(glPixelStorei, GL_UNPACK_IMAGE_HEIGHT, 0);
	check("...is 2 deep", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_DEPTH) == 2);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("...and holds images 2 and 3", ReadMacInt32(out) == slice_colour(0, 0, 2) && ReadMacInt32(out + 28) == slice_colour(0, 0, 2)
		&& ReadMacInt32(out + 32) == slice_colour(0, 0, 3) && ReadMacInt32(out + 60) == slice_colour(0, 0, 3));

	// glTexSubImage3D (3.8.2)
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	const uint32 white = volume(2, 1, 2, [](int, int, int) { return 0xffffffffu; });
	C(glTexSubImage3D, GL_TEXTURE_3D, 0, 1, 1, 4, 2, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("glTexSubImage3D", GL_NO_ERROR);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
	// Image 4, row 1: texels 1 and 2 are white, 0 and 3 as they were
	const uint32 row = out + (4 * 2 + 1) * 16;
	check("...writes its box", ReadMacInt32(row) == slice_colour(0, 0, 4) && ReadMacInt32(row + 4) == 0xffffffff
		&& ReadMacInt32(row + 8) == 0xffffffff && ReadMacInt32(row + 12) == slice_colour(0, 0, 4));
	check("...and image 5 too", ReadMacInt32(row + 32 + 4) == 0xffffffff);
	check("...and nothing else", ReadMacInt32(row - 16 + 4) == slice_colour(0, 0, 4) && ReadMacInt32(row + 64 + 4) == slice_colour(0, 0, 6));
	C(glTexSubImage3D, GL_TEXTURE_3D, 0, 1, 1, 7, 2, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("a box past the last image: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexSubImage3D, GL_TEXTURE_3D, 0, -1, 0, 0, 2, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("a box from -1 with no border: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glTexSubImage3D, GL_TEXTURE_3D, 3, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("a level not given: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glTexSubImage3D, GL_TEXTURE_2D, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("glTexSubImage3D of GL_TEXTURE_2D: GL_INVALID_ENUM", GL_INVALID_ENUM);

	// A border: the image is 2 more each way, and all of it comes back
	const uint32 bordered = volume(4, 4, 4, column_colour);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, bordered);
	check_error("glTexImage3D with a border", GL_NO_ERROR);
	check("...its width, border included", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_WIDTH) == 4 && level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_BORDER) == 1);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 5, 1, GL_RGBA, GL_UNSIGNED_BYTE, bordered);
	check_error("a depth of 5 with a border: GL_INVALID_VALUE", GL_INVALID_VALUE);

	// Luminance comes back as red alone (table 6.1), and through GL_LUMINANCE as itself
	const uint32 lum = bytes({10, 20, 30, 40, 50, 60, 70, 80});
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_LUMINANCE, 2, 2, 2, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, lum);
	check("a luminance 3D texture's internal format", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_LUMINANCE);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
	check("...read as RGBA: red, and alpha 1", ReadMacInt32(out) == 0x0a0000ff && ReadMacInt32(out + 28) == 0x500000ff);
	C(glGetTexImage, GL_TEXTURE_3D, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, out);
	check("...read as luminance", memcmp(Mac2HostAddr(out), Mac2HostAddr(lum), 8) == 0);
	check_error("...with no error", GL_NO_ERROR);

	const uint32 names = alloc(4);
	WriteMacInt32(names, name);
	C(glDeleteTextures, 1, names);
}

static void texture3d_drawing()
{
	const uint32 name = new_texture();
	C(glBindTexture, GL_TEXTURE_3D, name);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 2, 4, slice_colour));
	C(glEnable, GL_TEXTURE_3D);

	// Not complete: the default filter needs mipmaps, and there is one level (3.8.10)
	clear();
	C(glColor3f, 0.0, 1.0, 1.0);
	quad_r(0.125f);
	check_pixel("a 3D texture without its mipmaps is not drawn", 32, 24, 0x00ffff);

	nearest(GL_TEXTURE_3D);
	static const uint32 slices[4] = {0xff0000, 0x00ff00, 0x0000ff, 0xffffff};
	for (int k = 0; k < 4; k++) {
		clear();
		quad_r(0.125f + 0.25f * k);
		char what[64];
		snprintf(what, sizeof(what), "r %.3f draws image %d", 0.125 + 0.25 * k, k);
		check_pixel(what, 32, 24, slices[k]);
	}
	check_error("drawing with a 3D texture", GL_NO_ERROR);

	// Linear along r: halfway between two images, half of each (3.8.5)
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	clear();
	quad_r(0.25f);
	check_pixel("GL_LINEAR between images 0 and 1", 32, 24, 0x808000);
	clear();
	quad_r(0.375f);
	check_pixel("GL_LINEAR at the middle of image 1", 32, 24, 0x00ff00);
	// GL_REPEAT wraps r: at 0, half the last image and half the first
	clear();
	quad_r(0.0f);
	check_pixel("GL_REPEAT in r: images 3 and 0 at r 0", 32, 24, 0xff8080);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE_SGIS);
	clear();
	quad_r(0.0f);
	check_pixel("GL_CLAMP_TO_EDGE in r: image 0 at r 0", 32, 24, 0xff0000);
	clear();
	quad_r(1.5f);
	check_pixel("...and image 3 beyond 1", 32, 24, 0xffffff);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
	nearest(GL_TEXTURE_3D);
	clear();
	quad_r(1.375f);
	check_pixel("GL_REPEAT in r: 1.375 is image 1", 32, 24, 0x00ff00);

	// s and t still choose within the image
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 2, 4, column_colour));
	clear();
	quad_r(0.5f);
	check_pixel("s chooses the column: 0", 8, 24, 0xff0000);
	check_pixel("...1", 24, 24, 0x00ff00);
	check_pixel("...2", 40, 24, 0x0000ff);
	check_pixel("...3", 56, 24, 0xffffff);

	// The 3D texture wins over the 2D one where both are enabled (3.8.11)
	const uint32 flat = new_texture();
	C(glBindTexture, GL_TEXTURE_2D, flat);
	nearest(GL_TEXTURE_2D);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes({255, 0, 255, 255}));
	C(glEnable, GL_TEXTURE_2D);
	clear();
	quad_r(0.5f);
	check_pixel("GL_TEXTURE_3D over GL_TEXTURE_2D", 24, 24, 0x00ff00);
	C(glDisable, GL_TEXTURE_3D);
	clear();
	quad_r(0.5f);
	check_pixel("...and the 2D one with 3D off", 24, 24, 0xff00ff);
	C(glDisable, GL_TEXTURE_2D);
	C(glEnable, GL_TEXTURE_3D);

	// The texture matrix moves r as it moves s and t (2.10.2)
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 2, 4, slice_colour));
	C(glMatrixMode, GL_TEXTURE);
	C(glTranslatef, 0.0, 0.0, 0.5);
	clear();
	quad_r(0.125f);
	check_pixel("the texture matrix moves r", 32, 24, 0x0000ff);
	// ...and q divides it: (s, t, r, q) of (0.., 0.625 * 2, 2) after the matrix is r 0.875 at q 2, image 1
	C(glLoadIdentity);
	C(glBegin, GL_QUADS);
	C(glTexCoord4f, 0.0, 0.0, 0.75, 2.0); C(glVertex2f, -1.0, -1.0);
	C(glTexCoord4f, 2.0, 0.0, 0.75, 2.0); C(glVertex2f, 1.0, -1.0);
	C(glTexCoord4f, 2.0, 2.0, 0.75, 2.0); C(glVertex2f, 1.0, 1.0);
	C(glTexCoord4f, 0.0, 2.0, 0.75, 2.0); C(glVertex2f, -1.0, 1.0);
	C(glEnd);
	check_pixel("q divides r", 32, 24, 0x00ff00);
	C(glMatrixMode, GL_MODELVIEW);

	// glTexGen of r: the plane z + 0.5 * 0.25... r is 0.625 where z is 0.5
	C(glTexGeni, GL_R, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
	C(glTexGenfv, GL_R, GL_OBJECT_PLANE, floats({0, 0, 1, 0.125f}));
	C(glEnable, GL_TEXTURE_GEN_R);
	clear();
	C(glBegin, GL_QUADS);
	C(glTexCoord2f, 0.0, 0.0); C(glVertex3f, -1.0, -1.0, 0.5);
	C(glTexCoord2f, 1.0, 0.0); C(glVertex3f, 1.0, -1.0, 0.5);
	C(glTexCoord2f, 1.0, 1.0); C(glVertex3f, 1.0, 1.0, 0.5);
	C(glTexCoord2f, 0.0, 1.0); C(glVertex3f, -1.0, 1.0, 0.5);
	C(glEnd);
	check_pixel("glTexGen of r", 32, 24, 0x0000ff);
	C(glDisable, GL_TEXTURE_GEN_R);

	// r is interpolated across a primitive: from image 0 at the left to image 3 at the right
	clear();
	C(glBegin, GL_QUADS);
	C(glTexCoord3f, 0.0, 0.0, 0.0); C(glVertex2f, -1.0, -1.0);
	C(glTexCoord3f, 1.0, 0.0, 1.0); C(glVertex2f, 1.0, -1.0);
	C(glTexCoord3f, 1.0, 1.0, 1.0); C(glVertex2f, 1.0, 1.0);
	C(glTexCoord3f, 0.0, 1.0, 0.0); C(glVertex2f, -1.0, 1.0);
	C(glEnd);
	check_pixel("r across a quad: image 0", 8, 24, 0xff0000);
	check_pixel("...image 1", 24, 24, 0x00ff00);
	check_pixel("...image 2", 40, 24, 0x0000ff);
	check_pixel("...image 3", 56, 24, 0xffffff);
	// ...and in perspective: a quad that goes away to the right, w from 1 to 3
	clear();
	C(glBegin, GL_QUADS);
	C(glTexCoord3f, 0.0, 0.0, 0.0); C(glVertex4f, -1.0, -1.0, 0.0, 1.0);
	C(glTexCoord3f, 1.0, 0.0, 1.0); C(glVertex4f, 3.0, -3.0, 0.0, 3.0);
	C(glTexCoord3f, 1.0, 1.0, 1.0); C(glVertex4f, 3.0, 3.0, 0.0, 3.0);
	C(glTexCoord3f, 0.0, 1.0, 0.0); C(glVertex4f, -1.0, 1.0, 0.0, 1.0);
	C(glEnd);
	// At the window's middle 1/w is 2/3, and r is (0.5 * 1/3) / (2/3) = 0.25: the edge of images 0 and 1.
	// A quarter of the way along, r is (0.25 / 3) / (0.75 + 0.25 / 3) = 0.1: image 0; at 7/8, r is 0.7: image 2.
	check_pixel("r in perspective: image 0 a quarter along", 16, 24, 0xff0000);
	check_pixel("...image 2 at seven eighths", 56, 24, 0x0000ff);

	// glTexSubImage3D reaches a texture that has been drawn
	C(glTexSubImage3D, GL_TEXTURE_3D, 0, 0, 0, 1, 4, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 2, 1, [](int, int, int) { return 0xff00ffffu; }));
	clear();
	quad_r(0.375f);
	check_pixel("glTexSubImage3D of a drawn texture", 32, 24, 0xff00ff);

	// glCopyTexSubImage3D: the window, cleared to yellow, into image 2
	C(glClearColor, 1.0, 1.0, 0.0, 1.0);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glCopyTexSubImage3D, GL_TEXTURE_3D, 0, 0, 0, 2, 10, 10, 4, 2);
	check_error("glCopyTexSubImage3D", GL_NO_ERROR);
	clear();
	quad_r(0.625f);
	check_pixel("...draws what was copied", 32, 24, 0xffff00);
	clear();
	quad_r(0.875f);
	check_pixel("...and image 3 is as it was", 32, 24, 0xffffff);
	C(glCopyTexSubImage3D, GL_TEXTURE_3D, 0, 0, 0, 4, 10, 10, 4, 2);
	check_error("glCopyTexSubImage3D past the last image: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCopyTexSubImage3D, GL_TEXTURE_2D, 0, 0, 0, 0, 10, 10, 4, 2);
	check_error("glCopyTexSubImage3D of GL_TEXTURE_2D: GL_INVALID_ENUM", GL_INVALID_ENUM);

	// A border is not drawn with GL_REPEAT: the 2 by 2 by 2 inside a 4 by 4 by 4 image
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 4, 4, column_colour));
	clear();
	quad_r(0.25f);
	check_pixel("with a border, the inside is drawn: column 1", 16, 24, 0x00ff00);
	check_pixel("...and column 2", 48, 24, 0x0000ff);

	// Mipmaps: with every level, the texture is complete under a mipmap filter (3.8.10)
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 4, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(4, 2, 4, slice_colour));
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	C(glTexImage3D, GL_TEXTURE_3D, 1, GL_RGBA, 2, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(2, 1, 2, slice_colour));
	clear();
	C(glColor3f, 0.0, 1.0, 1.0);
	quad_r(0.125f);
	check_pixel("two of three levels: not complete", 32, 24, 0x00ffff);
	C(glTexImage3D, GL_TEXTURE_3D, 2, GL_RGBA, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(1, 1, 1, slice_colour));
	clear();
	quad_r(0.125f);
	check_pixel("all three levels: complete", 32, 24, 0xff0000);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 0x7fffffff);
	clear();
	quad_r(0.125f);
	check_pixel("...and with GL_TEXTURE_MAX_LEVEL 0x7fffffff", 32, 24, 0xff0000);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 1000);
	// A level of the wrong size breaks it again
	C(glTexImage3D, GL_TEXTURE_3D, 1, GL_RGBA, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(2, 2, 2, slice_colour));
	clear();
	quad_r(0.125f);
	check_pixel("level 1 of the wrong height: not complete", 32, 24, 0x00ffff);
	// ...but not when GL_TEXTURE_MAX_LEVEL leaves it out (3.8.10)
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 0);
	clear();
	quad_r(0.125f);
	check_pixel("GL_TEXTURE_MAX_LEVEL 0: complete with level 0 alone", 32, 24, 0xff0000);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 1000);

	// GL_TEXTURE_BASE_LEVEL: level 1 is drawn in place of level 0
	C(glTexImage3D, GL_TEXTURE_3D, 1, GL_RGBA, 2, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(2, 1, 2, [](int, int, int z) { return z ? 0xffff00ffu : 0x00ffffffu; }));
	nearest(GL_TEXTURE_3D);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, 1);
	clear();
	quad_r(0.75f);
	check_pixel("GL_TEXTURE_BASE_LEVEL 1 draws level 1", 32, 24, 0xffff00);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, 5);
	clear();
	C(glColor3f, 0.0, 1.0, 1.0);
	quad_r(0.75f);
	check_pixel("a base level that was not given: not complete", 32, 24, 0x00ffff);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, 0);
	C(glTexParameteri, GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, -1);
	check_error("a negative base level: GL_INVALID_VALUE", GL_INVALID_VALUE);

	// The environments work on a 3D texture's base format as on a 2D one's:
	// GL_MODULATE with a luminance texture scales the colour
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_LUMINANCE, 1, 1, 2, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, bytes({128, 255}));
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	clear();
	C(glColor3f, 1.0, 0.5, 0.0);
	quad_r(0.25f);
	check_pixel("GL_MODULATE with a luminance 3D texture", 32, 24, 0x804000);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glColor3f, 1.0, 1.0, 1.0);

	// Unit 1 with a 3D texture of its own, r from glMultiTexCoord3f
	if (get_int(GL_MAX_TEXTURE_UNITS_ARB) >= 2) {
		C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes({255, 255, 255, 255, 128, 128, 128, 255}));
		C(glActiveTextureARB, GL_TEXTURE0_ARB + 1);
		const uint32 second = new_texture();
		C(glBindTexture, GL_TEXTURE_3D, second);
		nearest(GL_TEXTURE_3D);
		C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(1, 1, 4, slice_colour));
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		C(glEnable, GL_TEXTURE_3D);
		clear();
		C(glBegin, GL_QUADS);
		static const float xy[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
		for (int i = 0; i < 4; i++) {
			C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB, 0.0, 0.0, 0.75);
			C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB + 1, 0.0, 0.0, 0.375);
			C(glVertex2f, (double)xy[i][0], (double)xy[i][1]);
		}
		C(glEnd);
		check_pixel("both units with 3D textures: grey times green", 32, 24, 0x008000);
		// Unit 1's r with its q: (.., 0.75, 2) is r 0.375
		clear();
		C(glBegin, GL_QUADS);
		for (int i = 0; i < 4; i++) {
			C(glMultiTexCoord3fARB, GL_TEXTURE0_ARB, 0.0, 0.0, 0.25);
			C(glMultiTexCoord4fARB, GL_TEXTURE0_ARB + 1, 0.0, 0.0, 1.25, 2.0);
			C(glVertex2f, (double)xy[i][0], (double)xy[i][1]);
		}
		C(glEnd);
		check_pixel("unit 1's q divides its r", 32, 24, 0x0000ff);
		C(glDisable, GL_TEXTURE_3D);
		C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		C(glActiveTextureARB, GL_TEXTURE0_ARB);
	}

	// In a display list: the image is the list's own copy (5.4)
	const uint32 list = C(glGenLists, 1);
	const uint32 image = volume(1, 1, 2, slice_colour);
	C(glNewList, list, GL_COMPILE);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	C(glEndList);
	memset(Mac2HostAddr(image), 0x40, 8);
	C(glCallList, list);
	clear();
	quad_r(0.75f);
	check_pixel("glTexImage3D in a display list keeps its image", 32, 24, 0x00ff00);
	check_error("...with no error", GL_NO_ERROR);
	C(glDeleteLists, list, 1);

	// EXT_texture3D's names are the same calls: their errors, their images
	// and their keeping in a display list
	C(glTexImage3DEXT, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, volume(1, 1, 4, slice_colour));
	C(glTexSubImage3DEXT, GL_TEXTURE_3D, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, volume(1, 1, 1, column_colour) /* red */);
	check_error("glTexImage3DEXT and glTexSubImage3DEXT", GL_NO_ERROR);
	clear();
	quad_r(0.125f);
	check_pixel("glTexSubImage3DEXT's slice", 32, 24, 0xff0000);
	clear();
	quad_r(0.625f);
	check_pixel("glTexImage3DEXT's", 32, 24, 0x0000ff);
	C(glTexImage3DEXT, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("glTexImage3DEXT of GL_TEXTURE_2D: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCopyTexSubImage3DEXT, GL_TEXTURE_3D, 0, 0, 0, 9, 0, 0, 1, 1);
	check_error("glCopyTexSubImage3DEXT past the last slice: GL_INVALID_VALUE", GL_INVALID_VALUE);
	const uint32 list2 = C(glGenLists, 1);
	const uint32 image2 = volume(1, 1, 2, slice_colour);
	C(glNewList, list2, GL_COMPILE);
	C(glTexImage3DEXT, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, image2);
	C(glEndList);
	memset(Mac2HostAddr(image2), 0x40, 8);
	clear();
	quad_r(0.625f);
	check_pixel("glTexImage3DEXT in a list that is compiled does nothing yet", 32, 24, 0x0000ff);
	C(glCallList, list2);
	clear();
	quad_r(0.75f);
	check_pixel("...and the list keeps its image", 32, 24, 0x00ff00);
	C(glBegin, GL_TRIANGLES);
	C(glTexImage3DEXT, GL_TEXTURE_3D, 0, GL_RGBA, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, image2);
	C(glEnd);
	check_error("glTexImage3DEXT between glBegin and glEnd: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glDeleteLists, list2, 1);

	C(glDisable, GL_TEXTURE_3D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	C(glBindTexture, GL_TEXTURE_3D, 0);
}

static void texture3d_tests()
{
	texture3d_state();
	texture3d_images();
	texture3d_drawing();
}
