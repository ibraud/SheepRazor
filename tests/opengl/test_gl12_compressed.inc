// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Compressed textures: ARB_texture_compression and EXT_texture_compression_s3tc.
// Included by test_gl12.cpp.

#include "../../SheepRazor/src/opengl/gl_s3tc.h"

// The S3TC arithmetic alone (gl_s3tc.h), against blocks worked out by hand from the extension's text
static void s3tc_codec()
{
	using namespace gl::s3tc;
	uint32 t[16];
	// Red and blue (0xf800, 0x001f), the first the greater: four colours.
	// Codes row by row, least significant first: 0 1 2 3 in every row.
	const uint8 four[8] = {0x00, 0xf8, 0x1f, 0x00, 0xe4, 0xe4, 0xe4, 0xe4};
	decode_block(four, RGB_DXT1, t);
	check("DXT1: code 0 is the first colour", t[0] == 0xffff0000);
	check("DXT1: code 1 is the second", t[1] == 0xff0000ff);
	check("DXT1: code 2 is two thirds of the first", t[2] == 0xffaa0055);
	check("DXT1: code 3 is two thirds of the second", t[3] == 0xff5500aa);
	check("DXT1: the rows follow", t[4] == 0xffff0000 && t[15] == 0xff5500aa);
	// The same two the other way round: three colours and black
	const uint8 three[8] = {0x1f, 0x00, 0x00, 0xf8, 0xe4, 0xe4, 0xe4, 0xe4};
	decode_block(three, RGB_DXT1, t);
	check("DXT1, first colour the less: code 2 is the middle", t[2] == 0xff800080);
	check("...and code 3 black", t[3] == 0xff000000);
	decode_block(three, RGBA_DXT1, t);
	check("...transparent in the format with alpha", t[3] == 0x00000000 && t[2] == 0xff800080);
	// DXT3: 4 bits of alpha a texel, then a colour block that has four colours either way
	uint8 dxt3[16] = {0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe};
	memcpy(dxt3 + 8, three, 8);
	decode_block(dxt3, RGBA_DXT3, t);
	check("DXT3: alpha 0 to 15, as 0 to 255", (t[0] >> 24) == 0 && (t[1] >> 24) == 0x11 && (t[15] >> 24) == 0xff);
	check("DXT3: four colours whatever their order", (t[2] & 0xffffff) == 0x5500aa && (t[3] & 0xffffff) == 0xaa0055);
	// DXT5: alphas 255 and 0 and six between; codes 0 to 7 then 0 to 7
	uint8 dxt5[16] = {255, 0, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa};
	memcpy(dxt5 + 8, four, 8);
	decode_block(dxt5, RGBA_DXT5, t);
	check("DXT5: codes 0 and 1 are the two alphas", (t[0] >> 24) == 255 && (t[1] >> 24) == 0);
	check("DXT5: codes 2 to 7 between them", (t[2] >> 24) == 219 && (t[3] >> 24) == 182 && (t[7] >> 24) == 36);
	const uint8 six[16] = {0, 255, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa};
	decode_block(six, RGBA_DXT5, t);
	check("DXT5, first alpha the less: four between, then 0 and 255", (t[2] >> 24) == 51 && (t[5] >> 24) == 204
		&& (t[6] >> 24) == 0 && (t[7] >> 24) == 255);
	check("the bytes of an image", image_bytes(RGB_DXT1, 8, 8) == 32 && image_bytes(RGBA_DXT5, 8, 4) == 32
		&& image_bytes(RGB_DXT1, 2, 1) == 8 && image_bytes(RGBA_DXT3, 16, 16) == 256);

	// Compressing: a block of two colours comes back as it was, in every format
	uint32 two[16];
	for (int i = 0; i < 16; i++)
		two[i] = i % 4 < 2 ? 0xffff0000 : 0xff0000ff;
	static const uint32 formats[4] = {RGB_DXT1, RGBA_DXT1, RGBA_DXT3, RGBA_DXT5};
	for (int f = 0; f < 4; f++) {
		uint8 b[16];
		encode_block(two, formats[f], b);
		decode_block(b, formats[f], t);
		check("a block of two colours compresses with no loss", memcmp(t, two, sizeof(t)) == 0);
	}
	// One colour: both of the block's colours alike, and no black
	uint32 one[16];
	for (int i = 0; i < 16; i++)
		one[i] = 0xff00ff00;
	for (int f = 0; f < 4; f++) {
		uint8 b[16];
		encode_block(one, formats[f], b);
		decode_block(b, formats[f], t);
		check("a block of one colour compresses with no loss", memcmp(t, one, sizeof(t)) == 0);
	}
	// A ramp from black to white: each texel within a step of the 4 colours
	uint32 ramp[16];
	for (int i = 0; i < 16; i++)
		ramp[i] = 0xff000000 | (uint32)(i * 17) * 0x010101;
	uint8 b[16];
	encode_block(ramp, RGB_DXT1, b);
	decode_block(b, RGB_DXT1, t);
	bool near = true;
	for (int i = 0; i < 16; i++)
		near = near && abs((int)(t[i] & 255) - (int)(ramp[i] & 255)) <= 43;
	check("a ramp compresses to the nearest of four greys", near && (t[0] & 255) == 0 && (t[15] & 255) == 255);
	// Alpha: DXT1 keeps a bit of it, DXT3 4 bits, DXT5 the ends and 6 between
	uint32 fade[16];
	for (int i = 0; i < 16; i++)
		fade[i] = (uint32)(i * 17) << 24 | 0x00ff00;
	encode_block(fade, RGBA_DXT1, b);
	decode_block(b, RGBA_DXT1, t);
	check("DXT1 with alpha: under a half is transparent", t[0] == 0 && t[7] == 0 && t[8] == 0xff00ff00 && t[15] == 0xff00ff00);
	encode_block(fade, RGBA_DXT3, b);
	decode_block(b, RGBA_DXT3, t);
	check("DXT3 keeps 16 alphas", memcmp(t, fade, sizeof(t)) == 0);
	encode_block(fade, RGBA_DXT5, b);
	decode_block(b, RGBA_DXT5, t);
	near = true;
	for (int i = 0; i < 16; i++)
		near = near && abs((int)(t[i] >> 24) - (int)(fade[i] >> 24)) <= 19;
	check("DXT5 keeps the ends of the alphas and the nearest of 6 between", near && (t[0] >> 24) == 0 && (t[15] >> 24) == 255);
	uint32 clear[16] = {};
	encode_block(clear, RGBA_DXT1, b);
	decode_block(b, RGBA_DXT1, t);
	check("DXT1 with alpha: a block all transparent", t[0] == 0 && t[15] == 0);
}

// An 8 by 8 RGBA image: the left half red, the right half blue (0xRRGGBBAA)
static uint32 halves(int x, int, int) { return x < 4 ? 0xff0000ffu : 0x0000ffffu; }

static void compressed_generic()
{
	const uint32 name = new_texture();
	C(glBindTexture, GL_TEXTURE_2D, name);
	nearest(GL_TEXTURE_2D);
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	const uint32 image = volume(8, 8, 1, halves);
	// The generic formats: the image is kept, in the base format, not compressed
	static const uint32 generic[6][2] = {
		{GL_COMPRESSED_ALPHA_ARB, GL_ALPHA}, {GL_COMPRESSED_LUMINANCE_ARB, GL_LUMINANCE},
		{GL_COMPRESSED_LUMINANCE_ALPHA_ARB, GL_LUMINANCE_ALPHA}, {GL_COMPRESSED_INTENSITY_ARB, GL_INTENSITY},
		{GL_COMPRESSED_RGB_ARB, GL_RGB}, {GL_COMPRESSED_RGBA_ARB, GL_RGBA}
	};
	for (int i = 0; i < 6; i++) {
		C(glTexImage2D, GL_TEXTURE_2D, 0, generic[i][0], 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
		check_error("glTexImage2D with a generic compressed format", GL_NO_ERROR);
		check("...its internal format is the base format", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == (int)generic[i][1]);
		check("...and it is not compressed", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 0);
		level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB);
		check_error("...so its compressed size is GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	}
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, scratch);
	check_error("glGetCompressedTexImageARB of it: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	C(glEnable, GL_TEXTURE_2D);
	clear();
	quad_r(0);
	check_pixel("GL_COMPRESSED_RGBA_ARB draws the image as given: red", 16, 24, 0xff0000, 0);
	check_pixel("...and blue", 48, 24, 0x0000ff, 0);
	C(glDisable, GL_TEXTURE_2D);
	// 1D, 3D and the proxies take them too
	C(glTexImage1D, GL_TEXTURE_1D, 0, GL_COMPRESSED_RGB_ARB, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("glTexImage1D with GL_COMPRESSED_RGB_ARB", GL_NO_ERROR);
	check("...is GL_RGB", level_int(GL_TEXTURE_1D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGB);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_COMPRESSED_LUMINANCE_ARB, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check_error("glTexImage3D with GL_COMPRESSED_LUMINANCE_ARB", GL_NO_ERROR);
	check("...is GL_LUMINANCE", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_LUMINANCE);
	C(glTexImage2D, GL_PROXY_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_ARB, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	check("the proxy says what it would be: GL_RGBA", level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGBA
		&& level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 0);
	C(glCopyTexImage2D, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_ARB, 0, 0, 8, 8, 0);
	check_error("glCopyTexImage2D with GL_COMPRESSED_RGB_ARB", GL_NO_ERROR);
	check("...is GL_RGB", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGB);

	// The formats glGet names, and the hint
	check("GL_NUM_COMPRESSED_TEXTURE_FORMATS_ARB", get_int(GL_NUM_COMPRESSED_TEXTURE_FORMATS_ARB) == 3);
	check("GL_COMPRESSED_TEXTURE_FORMATS_ARB", get_int(GL_COMPRESSED_TEXTURE_FORMATS_ARB, 0) == GL_COMPRESSED_RGB_S3TC_DXT1_EXT
		&& get_int(GL_COMPRESSED_TEXTURE_FORMATS_ARB, 1) == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
		&& get_int(GL_COMPRESSED_TEXTURE_FORMATS_ARB, 2) == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT);
	check("GL_TEXTURE_COMPRESSION_HINT_ARB starts as GL_DONT_CARE", get_int(GL_TEXTURE_COMPRESSION_HINT_ARB) == GL_DONT_CARE);
	C(glHint, GL_TEXTURE_COMPRESSION_HINT_ARB, GL_NICEST);
	check("...and is kept", get_int(GL_TEXTURE_COMPRESSION_HINT_ARB) == GL_NICEST);
	C(glPushAttrib, 0x8000);		// GL_HINT_BIT
	C(glHint, GL_TEXTURE_COMPRESSION_HINT_ARB, GL_FASTEST);
	C(glPopAttrib);
	check("...and comes back with GL_HINT_BIT", get_int(GL_TEXTURE_COMPRESSION_HINT_ARB) == GL_NICEST);
	C(glHint, GL_TEXTURE_COMPRESSION_HINT_ARB, GL_TEXTURE_2D);
	check_error("a hint that is none: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glHint, GL_TEXTURE_COMPRESSION_HINT_ARB, GL_DONT_CARE);
	check_error("the compressed queries", GL_NO_ERROR);

	// What glCompressedTexImage refuses whatever the format (the ARB's errors)
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_ARB, 8, 8, 0, 32, image);
	check_error("glCompressedTexImage2DARB with a generic format: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_RGB, 8, 8, 0, 32, image);
	check_error("...with a format not compressed: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexImage2DARB, GL_TEXTURE_1D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 32, image);
	check_error("...of GL_TEXTURE_1D: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexImage1DARB, GL_TEXTURE_1D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 0, 16, image);
	check_error("glCompressedTexImage1DARB with S3TC: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexImage3DARB, GL_TEXTURE_3D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 4, 0, 32, image);
	check_error("glCompressedTexImage3DARB with S3TC: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexSubImage1DARB, GL_TEXTURE_1D, 0, 0, 8, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, image);
	check_error("glCompressedTexSubImage1DARB with S3TC: GL_INVALID_ENUM", GL_INVALID_ENUM);
	C(glCompressedTexSubImage3DARB, GL_TEXTURE_3D, 0, 0, 0, 0, 4, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 32, image);
	check_error("glCompressedTexSubImage3DARB with S3TC: GL_INVALID_ENUM", GL_INVALID_ENUM);

	const uint32 names = alloc(4);
	WriteMacInt32(names, name);
	C(glDeleteTextures, 1, names);
}

// 8 by 8 texels as DXT1: the left blocks red, the right blue, in both rows of blocks
static uint32 dxt1_halves()
{
	std::vector<uint8> b;
	for (int i = 0; i < 4; i++) {
		static const uint8 red[8] = {0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0}, blue[8] = {0x1f, 0x00, 0x1f, 0x00, 0, 0, 0, 0};
		b.insert(b.end(), i % 2 ? blue : red, (i % 2 ? blue : red) + 8);
	}
	return bytes(b);
}

static void compressed_s3tc()
{
	const uint32 name = new_texture();
	C(glBindTexture, GL_TEXTURE_2D, name);
	nearest(GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	const uint32 blocks = dxt1_halves();
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 32, blocks);
	check_error("glCompressedTexImage2DARB with DXT1", GL_NO_ERROR);
	check("its internal format", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_COMPRESSED_RGB_S3TC_DXT1_EXT);
	check("it is compressed", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 1);
	check("its compressed size", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB) == 32);
	check("its width", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH) == 8);
	check_error("...with no error", GL_NO_ERROR);
	C(glEnable, GL_TEXTURE_2D);
	clear();
	quad_r(0);
	check_pixel("it draws: red on the left", 16, 24, 0xff0000, 0);
	check_pixel("...blue on the right", 48, 24, 0x0000ff, 0);
	const uint32 out = alloc(64);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, out);
	check_error("glGetCompressedTexImageARB", GL_NO_ERROR);
	check("...gives the bytes back", memcmp(Mac2HostAddr(out), Mac2HostAddr(blocks), 32) == 0 && ReadMacInt32(out + 32) == 0);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, -1, out);
	check_error("...of level -1: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glGetCompressedTexImageARB, GL_PROXY_TEXTURE_2D, 0, out);
	check_error("...of a proxy: GL_INVALID_ENUM", GL_INVALID_ENUM);
	// glGetTexImage gives the pixels
	const uint32 pixels = alloc(8 * 8 * 4);
	C(glGetTexImage, GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	check("glGetTexImage gives its pixels", ReadMacInt32(pixels) == 0xff0000ff && ReadMacInt32(pixels + 4 * 7) == 0x0000ffff);

	// What is wrong with a compressed image
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 31, blocks);
	check_error("a size that is not the image's: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 8, 8, 0, 32, blocks);
	check_error("...as DXT5, which is twice the bytes: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 1, 32, blocks);
	check_error("a border: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 2, 32, blocks);
	check_error("a border of 2: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, -1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 32, blocks);
	check_error("level -1: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 6, 8, 0, 32, blocks);
	check_error("a width of 6: GL_INVALID_VALUE", GL_INVALID_VALUE);
	check("the level stays", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB) == 32);

	// Levels smaller than a block are a block each
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, 8, blocks);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 2, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 2, 2, 0, 8, blocks);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 3, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 1, 1, 0, 8, blocks);
	check_error("levels of 4, 2 and 1 texels, a block each", GL_NO_ERROR);
	check("level 3's size", level_int(GL_TEXTURE_2D, 3, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB) == 8 && level_int(GL_TEXTURE_2D, 3, GL_TEXTURE_WIDTH) == 1);

	// glCompressedTexSubImage2DARB: whole blocks, of the level's own format
	static const uint8 green[8] = {0xe0, 0x07, 0xe0, 0x07, 0, 0, 0, 0};
	const uint32 one = bytes(std::vector<uint8>(green, green + 8));
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 4, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("glCompressedTexSubImage2DARB", GL_NO_ERROR);
	clear();
	quad_r(0);
	check_pixel("...draws its block: green at the bottom right", 48, 8, 0x00ff00, 0);
	check_pixel("...and leaves the block above", 48, 40, 0x0000ff, 0);
	check_pixel("...and the one beside", 16, 8, 0xff0000, 0);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, out);
	check("...and the bytes have it", memcmp(Mac2HostAddr(out + 8), green, 8) == 0 && memcmp(Mac2HostAddr(out), Mac2HostAddr(blocks), 8) == 0
		&& memcmp(Mac2HostAddr(out + 16), Mac2HostAddr(blocks + 16), 16) == 0);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 2, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("an offset that is no block's: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 0, 0, 2, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("a width that ends inside a block: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 4, 0, 4, 4, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 8, one);
	check_error("another format than the level's: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 4, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, one);
	check_error("a size that is not the blocks': GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 8, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("a block beyond the level: GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 2, 0, 0, 2, 2, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("the whole of a level of 2 texels", GL_NO_ERROR);

	// glTexSubImage2D of a compressed level: whole blocks, compressed again
	const uint32 white = volume(4, 4, 1, [](int, int, int) { return 0xffffffffu; });
	C(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 4, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("glTexSubImage2D of a compressed level", GL_NO_ERROR);
	clear();
	quad_r(0);
	check_pixel("...draws: white at the top left", 16, 40, 0xffffff, 0);
	check_pixel("...and leaves the block below", 16, 8, 0xff0000, 0);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, out);
	check("...and the bytes have a white block", ReadMacInt32(out + 16) == 0xffffffff);
	check("...and the level is still compressed", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 1);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 2, 4, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("...at an offset that is no block's: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 4, 4, 2, 4, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("...of a width that ends inside a block: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, white);
	check_error("...from the origin, any size", GL_NO_ERROR);
	// glCopyTexSubImage2D: the window, cleared to green
	C(glClearColor, 0.0, 1.0, 0.0, 1.0);
	C(glClear, GL_COLOR_BUFFER_BIT);
	C(glCopyTexSubImage2D, GL_TEXTURE_2D, 0, 4, 4, 0, 0, 4, 4);
	check_error("glCopyTexSubImage2D of a compressed level", GL_NO_ERROR);
	clear();
	quad_r(0);
	check_pixel("...draws what was copied", 48, 40, 0x00ff00, 0);
	C(glCopyTexSubImage2D, GL_TEXTURE_2D, 0, 1, 4, 0, 0, 4, 4);
	check_error("...at an offset that is no block's: GL_INVALID_OPERATION", GL_INVALID_OPERATION);

	// glTexImage2D compresses when asked for an S3TC format
	const uint32 image = volume(8, 8, 1, halves);
	static const uint32 formats[4] = {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
		GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT};
	for (int i = 0; i < 4; i++) {
		C(glTexImage2D, GL_TEXTURE_2D, 0, formats[i], 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
		check_error("glTexImage2D with an S3TC format", GL_NO_ERROR);
		check("...keeps it", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == (int)formats[i]
			&& level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 1);
		check("...in this many bytes", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB) == (i < 2 ? 32 : 64));
		clear();
		quad_r(0);
		check_pixel("...and draws it: red", 16, 24, 0xff0000, 0);
		check_pixel("...and blue", 48, 24, 0x0000ff, 0);
	}
	// ...and what it kept goes back in through glCompressedTexImage2DARB
	const uint32 kept = alloc(64);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, kept);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 8, 8, 0, 64, kept);
	check_error("the bytes glGetCompressedTexImageARB gave, given again", GL_NO_ERROR);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, out);
	check("...are kept as they are", memcmp(Mac2HostAddr(out), Mac2HostAddr(kept), 64) == 0);
	// Alpha through DXT5: a blend shows it
	const uint32 half = volume(4, 4, 1, [](int, int, int) { return 0xffffff80u; });
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, half);
	C(glEnable, GL_BLEND);
	C(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	clear();
	quad_r(0);
	check_pixel("DXT5's alpha blends", 32, 24, 0x808080);
	C(glDisable, GL_BLEND);

	// With a border, or in a 1D or 3D texture, the base format instead
	const uint32 bordered = volume(6, 6, 1, halves);
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 6, 6, 1, GL_RGBA, GL_UNSIGNED_BYTE, bordered);
	check_error("an S3TC format with a border", GL_NO_ERROR);
	check("...is GL_RGBA, not compressed", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGBA
		&& level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 0);
	C(glTexImage1D, GL_TEXTURE_1D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check("an S3TC format in a 1D texture is GL_RGB", level_int(GL_TEXTURE_1D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGB);
	C(glTexImage3D, GL_TEXTURE_3D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check("...and GL_RGBA in a 3D one", level_int(GL_TEXTURE_3D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_RGBA);
	check_error("...with no error", GL_NO_ERROR);

	// A level given anew without compression forgets its bytes
	C(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
	check("a level given anew as GL_RGBA is not compressed", level_int(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 0);
	C(glGetCompressedTexImageARB, GL_TEXTURE_2D, 0, out);
	check_error("...and has no compressed image: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glCompressedTexSubImage2DARB, GL_TEXTURE_2D, 0, 4, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, one);
	check_error("...nor takes blocks: GL_INVALID_OPERATION", GL_INVALID_OPERATION);

	// The proxy
	C(glCompressedTexImage2DARB, GL_PROXY_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 16, 16, 0, 256, 0);
	check_error("glCompressedTexImage2DARB of the proxy", GL_NO_ERROR);
	check("the proxy's format", level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT) == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
		&& level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 1 && level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_WIDTH) == 16);
	level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE_ARB);
	check_error("the proxy's compressed size: GL_INVALID_OPERATION", GL_INVALID_OPERATION);
	C(glTexImage2D, GL_PROXY_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	check("glTexImage2D of the proxy with an S3TC format", level_int(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_ARB) == 1);

	// In a display list the bytes are the list's own
	const uint32 list = C(glGenLists, 1);
	const uint32 mine = dxt1_halves();
	C(glNewList, list, GL_COMPILE);
	C(glCompressedTexImage2DARB, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 32, mine);
	C(glEndList);
	memset(Mac2HostAddr(mine), 0, 32);
	C(glCallList, list);
	clear();
	quad_r(0);
	check_pixel("glCompressedTexImage2DARB in a display list keeps its bytes", 16, 24, 0xff0000, 0);
	C(glDeleteLists, list, 1);
	check_error("...with no error", GL_NO_ERROR);

	C(glDisable, GL_TEXTURE_2D);
	C(glTexEnvi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	const uint32 names = alloc(4);
	WriteMacInt32(names, name);
	C(glDeleteTextures, 1, names);
}

static void compressed_tests()
{
	s3tc_codec();
	compressed_generic();
	compressed_s3tc();
}
