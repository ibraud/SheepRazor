// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// GL_VERSION says "1.2" (gl_context.h's version_string): so every command
// and every name that OpenGL 1.2 added to 1.1 must be there and answer as
// the OpenGL 1.2.1 specification has it. This walks them all: the list is
// gl_spec.inc's (from Khronos' registry: 4 commands and 41 names marked
// "1.2"), and a name of that list with no check here fails the test. The
// imaging subset (1.2.1, 3.6.2 and 4.1.6: optional in 1.2, named here as
// GL_ARB_imaging) has its 34 commands checked as exported, and its blend
// colour and equation as state; tests/opengl/test_imaging.cpp has the rest.
// Each feature's drawing is tested where it lives (the other .inc files,
// test_spec_core.cpp); this is the list, complete.
// Included by test_gl12.cpp.

#include <functional>
#include <map>

struct Spec12Command { const char *name, *where; };
struct Spec12Enum { const char *name; uint32 value; const char *where, *groups; };
static const Spec12Command spec12_commands[] = {
#define SPEC_COMMAND(name, where) {#name, where},
#define SPEC_ENUM(name, value, where, groups)
#include "gl_spec.inc"
#undef SPEC_COMMAND
#undef SPEC_ENUM
};
static const Spec12Enum spec12_enums[] = {
#define SPEC_COMMAND(name, where)
#define SPEC_ENUM(name, value, where, groups) {#name, value, where, groups},
#include "gl_spec.inc"
#undef SPEC_COMMAND
#undef SPEC_ENUM
};
// What the guest library exports (tools/gl/functions.txt)
static const char *const exported12[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "../../SheepRazor/src/opengl/gl_functions.inc"
#undef GL_FUNCTION
};

static bool is_exported(const char *name)
{
	for (const char *e : exported12)
		if (strcmp(e, name) == 0)
			return true;
	return false;
}

// A name of OpenGL 1.2's by its value in the registry
static uint32 E12(const char *name)
{
	for (const Spec12Enum &e : spec12_enums)
		if (strcmp(e.name, name) == 0 && strcmp(e.where, "1.2") == 0)
			return e.value;
	printf("FAIL  no name %s of OpenGL 1.2 in gl_spec.inc\n", name);
	exit(2);
}

static float get_float_12(uint32 pname, int i = 0)
{
	for (int k = 0; k < 16; k++)
		put_float(scratch + 4 * k, -12345.0f);
	C(glGetFloatv, pname, scratch);
	return get_float(scratch + 4 * i);
}

static void say12(const char *name, const char *what, bool ok)
{
	char line[200];
	snprintf(line, sizeof(line), "1.2 %s: %s", name, what);
	check(line, ok);
}

static void no_error12(const char *name, const char *what)
{
	char line[200];
	snprintf(line, sizeof(line), "1.2 %s: %s", name, what);
	check_error(line, GL_NO_ERROR);
}

// The texel of a 1 by 1 texture given as 'format' and 'type' from the bytes
// at 'data', read back as 0xRRGGBB
static uint32 texel_of(uint32 format, uint32 type, uint32 data)
{
	C(glPixelStorei, (uint32)GL_UNPACK_ALIGNMENT, 1);
	C(glPixelStorei, (uint32)GL_PACK_ALIGNMENT, 1);
	C(glTexImage2D, (uint32)GL_TEXTURE_2D, 0, (uint32)GL_RGBA, 1, 1, 0, format, type, data);
	WriteMacInt32(scratch, 0x12345678);
	C(glGetTexImage, (uint32)GL_TEXTURE_2D, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, scratch);
	return ReadMacInt32(scratch) >> 8;
}

// A packed type (3.6.4, table 3.8): the format it goes with, its size in
// bytes, and the value whose first component alone is all ones (red, with
// GL_RGB or GL_RGBA). The other of the two formats is GL_INVALID_OPERATION.
static void packed_type(const char *name, bool rgba, int size, uint32 red)
{
	const uint32 type = E12(name);
	const uint32 data = alloc(8);
	if (size == 1)
		WriteMacInt8(data, red);
	else if (size == 2)
		WriteMacInt16(data, red);
	else
		WriteMacInt32(data, red);
	const uint32 name2d = new_texture();
	C(glBindTexture, (uint32)GL_TEXTURE_2D, name2d);
	const uint32 got = texel_of(rgba ? GL_RGBA : GL_RGB, type, data);
	no_error12(name, "glTexImage2D and glGetTexImage take it");
	say12(name, "the first component is red", got == 0xff0000);
	C(glTexImage2D, (uint32)GL_TEXTURE_2D, 0, (uint32)GL_RGBA, 1, 1, 0, (uint32)(rgba ? GL_RGB : GL_RGBA), type, data);
	char line[200];
	snprintf(line, sizeof(line), "1.2 %s: GL_INVALID_OPERATION with a format of %d components", name, rgba ? 3 : 4);
	check_error(line, GL_INVALID_OPERATION);
	C(glRasterPos2f, -1.0, -1.0);
	C(glDrawPixels, 1, 1, (uint32)(rgba ? GL_RGBA : GL_RGB), type, data);
	no_error12(name, "glDrawPixels takes it");
	say12(name, "and draws red", close_to(pixel(0, 0), 0xff0000, 2));
	WriteMacInt32(data, 0);
	C(glReadPixels, 0, 0, 1, 1, (uint32)(rgba ? GL_RGBA : GL_RGB), type, data);
	no_error12(name, "glReadPixels takes it");
	const uint32 back = size == 1 ? ReadMacInt8(data) : size == 2 ? ReadMacInt16(data) : ReadMacInt32(data);
	// Alpha's bits apart (the window has alpha: what was drawn had none of its bits set)
	say12(name, "and gives the value back", (back & red) == red && (back & ~red) == 0);
	C(glBindTexture, (uint32)GL_TEXTURE_2D, 0);
	C(glDeleteTextures, 1, bytes({(uint8)(name2d >> 24), (uint8)(name2d >> 16), (uint8)(name2d >> 8), (uint8)name2d}));
	clear();
}

static void range12(const char *name, float least_top)
{
	const uint32 pname = E12(name);
	const float low = get_float_12(pname, 0), high = get_float_12(pname, 1);
	no_error12(name, "glGetFloatv answers");
	say12(name, "two values, and 1 is in the range", low != -12345.0f && high != -12345.0f && low <= 1 && high >= least_top);
}

static void pixel_store12(const char *name)
{
	const uint32 pname = E12(name);
	say12(name, "0 at the start", get_int(pname) == 0);
	C(glPixelStorei, pname, 3);
	no_error12(name, "glPixelStorei takes it");
	say12(name, "and keeps the value", get_int(pname) == 3);
	C(glPixelStorei, pname, -1);
	char line[200];
	snprintf(line, sizeof(line), "1.2 %s: a negative value is GL_INVALID_VALUE", name);
	check_error(line, GL_INVALID_VALUE);
	C(glPixelStorei, pname, 0);
}

static void tex_param12(const char *name, uint32 target, float start, float other)
{
	const uint32 pname = E12(name);
	put_float(scratch, -12345.0f);
	C(glGetTexParameterfv, target, pname, scratch);
	no_error12(name, "glGetTexParameterfv answers");
	say12(name, "the value at the start", get_float(scratch) == start);
	C(glTexParameterf, target, pname, other);
	no_error12(name, "glTexParameterf takes it");
	C(glGetTexParameterfv, target, pname, scratch);
	say12(name, "and keeps the value", get_float(scratch) == other);
	C(glTexParameterf, target, pname, start);
}

static uint32 red_volume(int, int, int) { return 0xff0000ff; }
static uint32 blue_volume(int, int, int) { return 0x0000ffff; }

// The texel (x, y, z) of the bound 3D texture's level 0, w by h by d, as 0xRRGGBB
static uint32 volume_texel(int w, int h, int d, int x, int y, int z)
{
	const uint32 out = alloc((uint32)(4 * w * h * d));
	C(glPixelStorei, (uint32)GL_PACK_ALIGNMENT, 1);
	C(glGetTexImage, E12("GL_TEXTURE_3D"), 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, out);
	return ReadMacInt32(out + 4 * ((z * h + y) * w + x)) >> 8;
}

static void version12_tests()
{
	// The version: "1.2", then nothing, a space or a release number (6.1.11)
	const char *v = version_string;
	check("GL_VERSION is 1.2", strncmp(v, "1.2", 3) == 0 && (v[3] == 0 || v[3] == ' ' || v[3] == '.'));

	C(glMatrixMode, (uint32)GL_PROJECTION); C(glLoadIdentity);
	C(glMatrixMode, (uint32)GL_MODELVIEW); C(glLoadIdentity);
	C(glDisable, (uint32)GL_TEXTURE_2D);
	clear();
	error();

	const uint32 T3 = E12("GL_TEXTURE_3D");

	// --- The commands ---
	int commands = 0;
	for (const Spec12Command &c : spec12_commands)
		if (strcmp(c.where, "1.2") == 0) {
			commands++;
			say12(c.name, "exported by the library", is_exported(c.name));
		}
	check("1.2: four commands in the registry's list", commands == 4);

	// glDrawRangeElements (2.8): draws as glDrawElements; end before start is GL_INVALID_VALUE
	C(glEnableClientState, (uint32)GL_VERTEX_ARRAY);
	C(glVertexPointer, 2, (uint32)GL_FLOAT, 0, floats({-1, -1, 3, -1, -1, 3}));
	C(glColor3f, 0.0, 1.0, 0.0);
	const uint32 indices = bytes({0, 0, 0, 1, 0, 2});
	C(glDrawRangeElements, (uint32)GL_TRIANGLES, 0, 2, 3, (uint32)GL_UNSIGNED_SHORT, indices);
	check_error("1.2 glDrawRangeElements: no error", GL_NO_ERROR);
	check_pixel("1.2 glDrawRangeElements: draws the triangle", W / 2, H / 2, 0x00ff00);
	C(glDrawRangeElements, (uint32)GL_TRIANGLES, 2, 0, 3, (uint32)GL_UNSIGNED_SHORT, indices);
	check_error("1.2 glDrawRangeElements: end before start is GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glDisableClientState, (uint32)GL_VERTEX_ARRAY);
	C(glColor3f, 1.0, 1.0, 1.0);

	// glTexImage3D, glTexSubImage3D, glCopyTexSubImage3D (3.8.1, 3.8.2)
	const uint32 name3 = new_texture();
	C(glBindTexture, T3, name3);
	C(glPixelStorei, (uint32)GL_UNPACK_ALIGNMENT, 1);
	C(glTexImage3D, T3, 0, (uint32)GL_RGBA, 4, 4, 2, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, volume(4, 4, 2, red_volume));
	check_error("1.2 glTexImage3D: no error", GL_NO_ERROR);
	check("1.2 glTexImage3D: the texels are kept", volume_texel(4, 4, 2, 1, 1, 1) == 0xff0000);
	C(glTexSubImage3D, T3, 0, 1, 1, 1, 2, 2, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, volume(2, 2, 1, blue_volume));
	check_error("1.2 glTexSubImage3D: no error", GL_NO_ERROR);
	check("1.2 glTexSubImage3D: the part is replaced", volume_texel(4, 4, 2, 1, 1, 1) == 0x0000ff);
	check("1.2 glTexSubImage3D: and no more", volume_texel(4, 4, 2, 0, 0, 1) == 0xff0000 && volume_texel(4, 4, 2, 1, 1, 0) == 0xff0000);
	C(glTexSubImage3D, T3, 0, 3, 0, 0, 2, 1, 1, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, volume(2, 1, 1, blue_volume));
	check_error("1.2 glTexSubImage3D: past the image is GL_INVALID_VALUE", GL_INVALID_VALUE);
	C(glClearColor, 0.0, 1.0, 0.0, 1.0);
	C(glClear, (uint32)GL_COLOR_BUFFER_BIT);
	C(glCopyTexSubImage3D, T3, 0, 0, 0, 0, 0, 0, 2, 2);
	check_error("1.2 glCopyTexSubImage3D: no error", GL_NO_ERROR);
	check("1.2 glCopyTexSubImage3D: the window's pixels in one slice", volume_texel(4, 4, 2, 1, 1, 0) == 0x00ff00
		&& volume_texel(4, 4, 2, 2, 2, 0) == 0xff0000 && volume_texel(4, 4, 2, 0, 0, 1) == 0xff0000);
	clear();

	// --- The names ---
	std::map<std::string, std::function<void(const char *)> > names;
	// Packed pixel types (3.6.4)
	names["GL_UNSIGNED_BYTE_3_3_2"] = [](const char *n) { packed_type(n, false, 1, 0xe0); };
	names["GL_UNSIGNED_BYTE_2_3_3_REV"] = [](const char *n) { packed_type(n, false, 1, 0x07); };
	names["GL_UNSIGNED_SHORT_5_6_5"] = [](const char *n) { packed_type(n, false, 2, 0xf800); };
	names["GL_UNSIGNED_SHORT_5_6_5_REV"] = [](const char *n) { packed_type(n, false, 2, 0x001f); };
	names["GL_UNSIGNED_SHORT_4_4_4_4"] = [](const char *n) { packed_type(n, true, 2, 0xf000); };
	names["GL_UNSIGNED_SHORT_4_4_4_4_REV"] = [](const char *n) { packed_type(n, true, 2, 0x000f); };
	names["GL_UNSIGNED_SHORT_5_5_5_1"] = [](const char *n) { packed_type(n, true, 2, 0xf800); };
	names["GL_UNSIGNED_SHORT_1_5_5_5_REV"] = [](const char *n) { packed_type(n, true, 2, 0x001f); };
	names["GL_UNSIGNED_INT_8_8_8_8"] = [](const char *n) { packed_type(n, true, 4, 0xff000000); };
	names["GL_UNSIGNED_INT_8_8_8_8_REV"] = [](const char *n) { packed_type(n, true, 4, 0x000000ff); };
	names["GL_UNSIGNED_INT_10_10_10_2"] = [](const char *n) { packed_type(n, true, 4, 0xffc00000); };
	names["GL_UNSIGNED_INT_2_10_10_10_REV"] = [](const char *n) { packed_type(n, true, 4, 0x000003ff); };
	// GL_BGR and GL_BGRA (3.6.4, table 3.6): the first byte is blue
	const auto bgr = [](const char *n) {
		const uint32 name2d = new_texture();
		C(glBindTexture, (uint32)GL_TEXTURE_2D, name2d);
		const uint32 got = texel_of(E12(n), GL_UNSIGNED_BYTE, bytes({255, 0, 0, 255}));
		no_error12(n, "glTexImage2D takes it");
		say12(n, "the first component is blue", got == 0x0000ff);
		C(glBindTexture, (uint32)GL_TEXTURE_2D, 0);
		C(glDeleteTextures, 1, bytes({(uint8)(name2d >> 24), (uint8)(name2d >> 16), (uint8)(name2d >> 8), (uint8)name2d}));
	};
	names["GL_BGR"] = bgr;
	names["GL_BGRA"] = bgr;
	// Images of 3D textures in memory (3.6.1, 4.3.2)
	for (const char *n : {"GL_PACK_SKIP_IMAGES", "GL_PACK_IMAGE_HEIGHT", "GL_UNPACK_SKIP_IMAGES", "GL_UNPACK_IMAGE_HEIGHT"})
		names[n] = pixel_store12;
	// 3D textures (3.8.1; state in 6.2)
	names["GL_TEXTURE_3D"] = [T3](const char *n) {
		say12(n, "off at the start", C(glIsEnabled, T3) == 0);
		C(glEnable, T3);
		no_error12(n, "glEnable takes it");
		say12(n, "glIsEnabled says so", C(glIsEnabled, T3) == 1);
		C(glDisable, T3);
	};
	names["GL_TEXTURE_BINDING_3D"] = [name3](const char *n) {
		say12(n, "the name bound to GL_TEXTURE_3D", (uint32)get_int(E12(n)) == name3);
		no_error12(n, "glGetIntegerv answers");
	};
	names["GL_PROXY_TEXTURE_3D"] = [](const char *n) {
		const uint32 proxy = E12(n);
		C(glTexImage3D, proxy, 0, (uint32)GL_RGBA, 8, 8, 8, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, 0);
		no_error12(n, "glTexImage3D takes it");
		say12(n, "an image that fits keeps its size", level_int(proxy, 0, GL_TEXTURE_WIDTH) == 8
			&& level_int(proxy, 0, E12("GL_TEXTURE_DEPTH")) == 8);
		C(glTexImage3D, proxy, 0, (uint32)GL_RGBA, 1 << 20, 1 << 20, 1 << 20, 0, (uint32)GL_RGBA, (uint32)GL_UNSIGNED_BYTE, 0);
		no_error12(n, "an image too large is no error");
		say12(n, "and its size is 0", level_int(proxy, 0, GL_TEXTURE_WIDTH) == 0 && level_int(proxy, 0, E12("GL_TEXTURE_DEPTH")) == 0);
	};
	names["GL_TEXTURE_DEPTH"] = [T3](const char *n) {
		say12(n, "the depth of the level", level_int(T3, 0, E12(n)) == 2);
		no_error12(n, "glGetTexLevelParameteriv answers");
		say12(n, "1 for a 2D image", level_int(GL_PROXY_TEXTURE_2D, 0, E12(n)) <= 1);
		error();
	};
	names["GL_TEXTURE_WRAP_R"] = [T3](const char *n) { tex_param12(n, T3, (float)GL_REPEAT, (float)E12("GL_CLAMP_TO_EDGE")); };
	names["GL_MAX_3D_TEXTURE_SIZE"] = [](const char *n) {
		say12(n, "at least 16", get_int(E12(n)) >= 16);		// Table 6.24's least
		no_error12(n, "glGetIntegerv answers");
	};
	// glDrawRangeElements' advice (2.8)
	for (const char *n : {"GL_MAX_ELEMENTS_VERTICES", "GL_MAX_ELEMENTS_INDICES"})
		names[n] = [](const char *nm) {
			say12(nm, "a count", get_int(E12(nm)) > 0);
			no_error12(nm, "glGetIntegerv answers");
		};
	// Texture parameters (3.8.3, table 3.17; 3.8.4)
	names["GL_CLAMP_TO_EDGE"] = [](const char *n) {
		for (uint32 axis : {(uint32)GL_TEXTURE_WRAP_S, (uint32)GL_TEXTURE_WRAP_T}) {
			C(glTexParameteri, (uint32)GL_TEXTURE_2D, axis, E12(n));
			no_error12(n, "glTexParameteri takes it");
			say12(n, "and keeps it", (uint32)tex_int(GL_TEXTURE_2D, axis) == E12(n));
			C(glTexParameteri, (uint32)GL_TEXTURE_2D, axis, (uint32)GL_REPEAT);
		}
	};
	names["GL_TEXTURE_MIN_LOD"] = [](const char *n) { tex_param12(n, GL_TEXTURE_2D, -1000, 2.5f); };
	names["GL_TEXTURE_MAX_LOD"] = [](const char *n) { tex_param12(n, GL_TEXTURE_2D, 1000, 3.5f); };
	names["GL_TEXTURE_BASE_LEVEL"] = [](const char *n) {
		tex_param12(n, GL_TEXTURE_2D, 0, 2);
		C(glTexParameteri, (uint32)GL_TEXTURE_2D, E12(n), -1);
		check_error("1.2 GL_TEXTURE_BASE_LEVEL: a negative level is GL_INVALID_VALUE", GL_INVALID_VALUE);
	};
	names["GL_TEXTURE_MAX_LEVEL"] = [](const char *n) { tex_param12(n, GL_TEXTURE_2D, 1000, 4); };
	// Point sizes and line widths (3.3, 3.4; the 1.1 names have the smooth ranges' values)
	names["GL_SMOOTH_POINT_SIZE_RANGE"] = [](const char *n) { range12(n, 1); };
	names["GL_SMOOTH_LINE_WIDTH_RANGE"] = [](const char *n) { range12(n, 1); };
	names["GL_ALIASED_POINT_SIZE_RANGE"] = [](const char *n) { range12(n, 1); };
	names["GL_ALIASED_LINE_WIDTH_RANGE"] = [](const char *n) { range12(n, 1); };
	for (const char *n : {"GL_SMOOTH_POINT_SIZE_GRANULARITY", "GL_SMOOTH_LINE_WIDTH_GRANULARITY"})
		names[n] = [](const char *nm) {
			say12(nm, "one value", get_float_12(E12(nm)) != -12345.0f && get_float_12(E12(nm), 1) == -12345.0f);
			no_error12(nm, "glGetFloatv answers");
		};
	// Normals rescaled (2.10.3)
	names["GL_RESCALE_NORMAL"] = [](const char *n) {
		const uint32 cap = E12(n);
		say12(n, "off at the start", C(glIsEnabled, cap) == 0);
		C(glEnable, cap);
		no_error12(n, "glEnable takes it");
		say12(n, "glIsEnabled says so", C(glIsEnabled, cap) == 1 && get_int(cap) == 1);
		C(glDisable, cap);
	};
	// The specular colour apart (2.13.1)
	names["GL_LIGHT_MODEL_COLOR_CONTROL"] = [](const char *n) {
		const uint32 pname = E12(n);
		say12(n, "GL_SINGLE_COLOR at the start", (uint32)get_int(pname) == E12("GL_SINGLE_COLOR"));
		C(glLightModeli, pname, E12("GL_SEPARATE_SPECULAR_COLOR"));
		no_error12(n, "glLightModeli takes GL_SEPARATE_SPECULAR_COLOR");
		say12(n, "and keeps it", (uint32)get_int(pname) == E12("GL_SEPARATE_SPECULAR_COLOR"));
		C(glLightModeli, pname, (uint32)GL_SMOOTH);
		check_error("1.2 GL_LIGHT_MODEL_COLOR_CONTROL: another value is GL_INVALID_ENUM", GL_INVALID_ENUM);
		C(glLightModeli, pname, E12("GL_SINGLE_COLOR"));
		no_error12(n, "glLightModeli takes GL_SINGLE_COLOR");
	};
	// The two values are checked with the parameter
	names["GL_SINGLE_COLOR"] = [](const char *n) { say12(n, "a value of GL_LIGHT_MODEL_COLOR_CONTROL", E12(n) == 0x81f9); };
	names["GL_SEPARATE_SPECULAR_COLOR"] = [](const char *n) { say12(n, "a value of GL_LIGHT_MODEL_COLOR_CONTROL", E12(n) == 0x81fa); };

	int walked = 0;
	for (const Spec12Enum &e : spec12_enums) {
		if (strcmp(e.where, "1.2") != 0)
			continue;
		walked++;
		const auto it = names.find(e.name);
		say12(e.name, "has a check here", it != names.end());
		if (it != names.end())
			it->second(e.name);
		no_error12(e.name, "no error left");
	}
	check("1.2: 41 names in the registry's list, each walked", walked == 41 && names.size() == 41);
	C(glBindTexture, T3, 0);
	C(glDeleteTextures, 1, bytes({(uint8)(name3 >> 24), (uint8)(name3 >> 16), (uint8)(name3 >> 8), (uint8)name3}));

	// --- The imaging subset (optional in 1.2; named as GL_ARB_imaging) ---
	check("1.2 imaging: GL_ARB_imaging is named", ExtensionString().find("GL_ARB_imaging ") != std::string::npos);
	static const char *const imaging[34] = {
		"glBlendColor", "glBlendEquation", "glColorTable", "glColorTableParameterfv", "glColorTableParameteriv",
		"glCopyColorTable", "glGetColorTable", "glGetColorTableParameterfv", "glGetColorTableParameteriv",
		"glColorSubTable", "glCopyColorSubTable", "glConvolutionFilter1D", "glConvolutionFilter2D",
		"glConvolutionParameterf", "glConvolutionParameterfv", "glConvolutionParameteri", "glConvolutionParameteriv",
		"glCopyConvolutionFilter1D", "glCopyConvolutionFilter2D", "glGetConvolutionFilter",
		"glGetConvolutionParameterfv", "glGetConvolutionParameteriv", "glGetSeparableFilter", "glSeparableFilter2D",
		"glGetHistogram", "glGetHistogramParameterfv", "glGetHistogramParameteriv", "glGetMinmax",
		"glGetMinmaxParameterfv", "glGetMinmaxParameteriv", "glHistogram", "glMinmax", "glResetHistogram", "glResetMinmax"
	};
	for (const char *n : imaging)
		say12(n, "exported by the library", is_exported(n));
	// The blend colour and equation (4.1.6)
	enum { BLEND_COLOR = 0x8005, FUNC_ADD = 0x8006, MIN = 0x8007, MAX = 0x8008, BLEND_EQUATION = 0x8009,
		FUNC_SUBTRACT = 0x800a, FUNC_REVERSE_SUBTRACT = 0x800b };
	check("1.2 imaging: the blend colour is 0 0 0 0 at the start", get_float_12(BLEND_COLOR, 0) == 0 && get_float_12(BLEND_COLOR, 3) == 0);
	C(glBlendColor, 0.25, 0.5, 0.75, 1.0);
	check_error("1.2 imaging: glBlendColor", GL_NO_ERROR);
	check("1.2 imaging: GL_BLEND_COLOR gives it back", get_float_12(BLEND_COLOR, 0) == 0.25f && get_float_12(BLEND_COLOR, 1) == 0.5f
		&& get_float_12(BLEND_COLOR, 2) == 0.75f && get_float_12(BLEND_COLOR, 3) == 1.0f);
	C(glBlendColor, 0.0, 0.0, 0.0, 0.0);
	check("1.2 imaging: GL_FUNC_ADD at the start", get_int(BLEND_EQUATION) == FUNC_ADD);
	for (uint32 mode : {(uint32)MIN, (uint32)MAX, (uint32)FUNC_SUBTRACT, (uint32)FUNC_REVERSE_SUBTRACT, (uint32)FUNC_ADD}) {
		C(glBlendEquation, mode);
		check_error("1.2 imaging: glBlendEquation takes the mode", GL_NO_ERROR);
		check("1.2 imaging: GL_BLEND_EQUATION gives it back", (uint32)get_int(BLEND_EQUATION) == mode);
	}
	C(glBlendEquation, (uint32)GL_SMOOTH);
	check_error("1.2 imaging: another mode is GL_INVALID_ENUM", GL_INVALID_ENUM);
	// The other stages answer: off at the start, and the colour matrix is the identity
	enum { COLOR_TABLE = 0x80d0, CONVOLUTION_2D = 0x8011, HISTOGRAM = 0x8024, MINMAX = 0x802e, COLOR_MATRIX = 0x80b1,
		MAX_COLOR_MATRIX_STACK_DEPTH = 0x80b3 };
	for (uint32 cap : {(uint32)COLOR_TABLE, (uint32)CONVOLUTION_2D, (uint32)HISTOGRAM, (uint32)MINMAX}) {
		check("1.2 imaging: a stage is off at the start", C(glIsEnabled, cap) == 0);
		check_error("1.2 imaging: glIsEnabled of a stage", GL_NO_ERROR);
	}
	check("1.2 imaging: the colour matrix is the identity", get_float_12(COLOR_MATRIX, 0) == 1 && get_float_12(COLOR_MATRIX, 1) == 0
		&& get_float_12(COLOR_MATRIX, 5) == 1 && get_float_12(COLOR_MATRIX, 15) == 1);
	check("1.2 imaging: its stack is at least 2 deep", get_int(MAX_COLOR_MATRIX_STACK_DEPTH) >= 2);
	check_error("1.2: no error left", GL_NO_ERROR);
}
