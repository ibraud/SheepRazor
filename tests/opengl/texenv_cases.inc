// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The texture environments, as numbers and as pictures: GL_EXT_texture_env_combine
// and GL_ARB_texture_env_combine (the combiners), the two texture_env_dot3
// extensions, GL_ARB_texture_env_crossbar (another unit's texture as a
// source), and the older environments of OpenGL 1.2.1's table 3.11 with
// ARB_texture_env_add. What is wanted is worked out here from those texts
// (te_reference), not from the library.
//
// Included by tests/opengl/test_texenv.cpp, which draws on the software GPU
// of soft_gpu.h, and by tools/gl/gltest/gltest.cpp, which draws on the
// host's. Each gives: C(call, arguments), alloc(), te_floats(), te_float_at(),
// te_pixel(x, y) as 0xRRGGBB with y up, te_report(what, ok, detail), and
// TE_W and TE_H, the size of what te_view() makes the viewport.

enum {
	TE_TEXTURE_ENV = 0x2300, TE_TEXTURE_ENV_MODE = 0x2200, TE_TEXTURE_ENV_COLOR = 0x2201,
	TE_MODULATE = 0x2100, TE_DECAL = 0x2101, TE_BLEND = 0x0be2, TE_REPLACE = 0x1e01, TE_ADD = 0x0104,
	TE_COMBINE = 0x8570, TE_COMBINE_RGB = 0x8571, TE_COMBINE_ALPHA = 0x8572, TE_RGB_SCALE = 0x8573,
	TE_ADD_SIGNED = 0x8574, TE_INTERPOLATE = 0x8575, TE_CONSTANT = 0x8576, TE_PRIMARY_COLOR = 0x8577,
	TE_PREVIOUS = 0x8578, TE_SOURCE0_RGB = 0x8580, TE_SOURCE0_ALPHA = 0x8588, TE_OPERAND0_RGB = 0x8590,
	TE_OPERAND0_ALPHA = 0x8598, TE_ALPHA_SCALE = 0x0d1c, TE_SUBTRACT = 0x84e7,
	TE_DOT3_RGB_ARB = 0x86ae, TE_DOT3_RGBA_ARB = 0x86af, TE_DOT3_RGB_EXT = 0x8740, TE_DOT3_RGBA_EXT = 0x8741,
	TE_TEXTURE = 0x1702, TE_SRC_COLOR = 0x0300, TE_ONE_MINUS_SRC_COLOR = 0x0301, TE_SRC_ALPHA = 0x0302,
	TE_ONE_MINUS_SRC_ALPHA = 0x0303, TE_ZERO = 0,
	TE_ALPHA = 0x1906, TE_RGB = 0x1907, TE_RGBA = 0x1908, TE_LUMINANCE = 0x1909, TE_LUMINANCE_ALPHA = 0x190a,
	TE_INTENSITY = 0x8049,
	TE_TEXTURE_2D = 0x0de1, TE_TEXTURE0 = 0x84c0, TE_TEXTURE1 = 0x84c1, TE_QUADS = 7, TE_UNSIGNED_BYTE = 0x1401,
	TE_TEXTURE2 = 0x84c2, TE_TEXTURE31 = 0x84df, TE_NEAREST_MIPMAP_NEAREST = 0x2700,
	TE_NEAREST = 0x2600, TE_TEXTURE_MAG_FILTER = 0x2800, TE_TEXTURE_MIN_FILTER = 0x2801,
	TE_FOG = 0x0b60, TE_FOG_MODE = 0x0b65, TE_FOG_START = 0x0b63, TE_FOG_END = 0x0b64, TE_FOG_COLOR = 0x0b66,
	TE_LINEAR = 0x2601, TE_COLOR_SUM = 0x8458, TE_ALPHA_TEST = 0x0bc0, TE_GREATER = 0x0204, TE_BLEND_CAP = 0x0be2,
	TE_INVALID_ENUM = 0x0500, TE_INVALID_VALUE = 0x0501, TE_TEXTURE_BIT = 0x40000, TE_COMPILE = 0x1300,
	TE_COLOR_BUFFER_BIT = 0x4000, TE_DEPTH_BUFFER_BIT = 0x100, TE_UNPACK_ALIGNMENT = 0x0cf5,
	TE_MODELVIEW = 0x1700, TE_PROJECTION = 0x1701, TE_DEPTH_TEST = 0x0b71, TE_LIGHTING = 0x0b50
};

// A unit's texture and environment
struct TeUnit {
	bool on;
	bool incomplete;			// Its texture lacks the levels its filter needs: no valid texture
	uint32 base;				// The texture's base internal format
	uint8 texel[4];				// Its one texel as given: r g b a
	uint32 mode;				// GL_TEXTURE_ENV_MODE
	float constant[4];			// GL_TEXTURE_ENV_COLOR
	uint32 f_rgb, f_alpha;		// With TE_COMBINE: the functions,
	uint32 src_rgb[3], op_rgb[3], src_alpha[3], op_alpha[3];	// the sources and operands,
	int scale_rgb, scale_alpha;	// and the scales
};

// What comes after the units
struct TeAfter {
	bool sum;					// The colour sum, of 'secondary'
	float secondary[3];
	bool fog;					// Fog by a half towards fog_color
	float fog_color[3];
	bool alpha_test;			// Fragments pass with alpha above 0.5
};

static TeUnit te_unit(uint32 base, uint32 rgba, uint32 mode)
{
	TeUnit u;
	memset(&u, 0, sizeof(u));
	u.on = true;
	u.base = base;
	u.texel[0] = rgba >> 24; u.texel[1] = rgba >> 16; u.texel[2] = rgba >> 8; u.texel[3] = rgba;
	u.mode = mode;
	u.f_rgb = u.f_alpha = TE_MODULATE;
	u.src_rgb[0] = u.src_alpha[0] = TE_TEXTURE;
	u.src_rgb[1] = u.src_alpha[1] = TE_PREVIOUS;
	u.src_rgb[2] = u.src_alpha[2] = TE_CONSTANT;
	u.op_rgb[0] = u.op_rgb[1] = TE_SRC_COLOR;
	u.op_rgb[2] = u.op_alpha[0] = u.op_alpha[1] = u.op_alpha[2] = TE_SRC_ALPHA;
	u.scale_rgb = u.scale_alpha = 1;
	return u;
}
static TeUnit te_off()
{
	TeUnit u = te_unit(TE_RGBA, 0xffffffff, TE_MODULATE);
	u.on = false;
	return u;
}

static double te_clamp(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

// A unit's texture as a source: its colour and alpha as its base format
// gives them (the combine extensions' table 3.23, which is OpenGL 1.2.1's
// table 3.11 read for a source)
static void te_texel(const TeUnit &u, double *t, bool &has_colour, bool &has_alpha)
{
	const double r = u.texel[0] / 255.0, g = u.texel[1] / 255.0, b = u.texel[2] / 255.0, a = u.texel[3] / 255.0;
	t[0] = r; t[1] = g; t[2] = b; t[3] = a;
	has_colour = has_alpha = true;
	switch (u.base) {
	case TE_ALPHA: t[0] = t[1] = t[2] = 0; has_colour = false; break;
	case TE_LUMINANCE: t[1] = t[2] = r; t[3] = 1; has_alpha = false; break;
	case TE_LUMINANCE_ALPHA: t[1] = t[2] = r; break;
	case TE_INTENSITY: t[1] = t[2] = t[3] = r; break;
	case TE_RGB: t[3] = 1; has_alpha = false; break;
	}
}

// How many arguments a function takes
static int te_arguments(uint32 f) { return f == TE_REPLACE ? 1 : f == TE_INTERPOLATE ? 3 : 2; }

// Whether a unit's combiner takes the texture of unit m, by its number
// (ARB_texture_env_crossbar's GL_TEXTUREm_ARB). The arguments its
// functions do not take are not counted, nor is alpha's function where
// GL_DOT3_RGBA puts the dot product there: the text says "references"
// and no more, and this is the reading taken.
static bool te_refers(const TeUnit &u, int m)
{
	if (u.mode != TE_COMBINE)
		return false;
	const bool rgba = u.f_rgb == TE_DOT3_RGBA_ARB || u.f_rgb == TE_DOT3_RGBA_EXT;
	for (int k = 0; k < 3; k++)
		if ((k < te_arguments(u.f_rgb) && u.src_rgb[k] == (uint32)(TE_TEXTURE0 + m))
			|| (!rgba && k < te_arguments(u.f_alpha) && u.src_alpha[k] == (uint32)(TE_TEXTURE0 + m)))
			return true;
	return false;
}

// What unit n of the two leaves: 'out' from the fragment's colour 'primary'
// and what the unit before left, 'previous' (all r g b a)
static void te_unit_result(const TeUnit *units, int n, const double *primary, const double *previous, double *out)
{
	const TeUnit &u = units[n];
	double t[4], other[4];
	bool has_colour, has_alpha, other_colour, other_alpha;
	te_texel(u, t, has_colour, has_alpha);
	te_texel(units[1 - n], other, other_colour, other_alpha);
	const double *p = previous, *k = NULL;
	double kc[4];
	for (int i = 0; i < 4; i++)
		kc[i] = u.constant[i];
	k = kc;
	if (u.mode != TE_COMBINE) {
		// OpenGL 1.2.1, table 3.11, and ARB_texture_env_add's row
		for (int i = 0; i < 4; i++)
			out[i] = p[i];
		const bool intensity = u.base == TE_INTENSITY;
		switch (u.mode) {
		case TE_REPLACE:
			for (int i = 0; i < 3 && has_colour; i++) out[i] = t[i];
			if (has_alpha) out[3] = t[3];
			break;
		case TE_MODULATE:
			for (int i = 0; i < 3 && has_colour; i++) out[i] = p[i] * t[i];
			if (has_alpha) out[3] = p[3] * t[3];
			break;
		case TE_DECAL:
			// Defined for GL_RGB and GL_RGBA; for the others the unit draws nothing here
			if (u.base == TE_RGB || u.base == TE_RGBA)
				for (int i = 0; i < 3; i++) out[i] = p[i] * (1 - t[3]) + t[i] * t[3];
			break;
		case TE_BLEND:
			for (int i = 0; i < 3 && has_colour; i++) out[i] = p[i] * (1 - t[i]) + k[i] * t[i];
			if (intensity) out[3] = p[3] * (1 - t[3]) + k[3] * t[3];
			else if (has_alpha) out[3] = p[3] * t[3];
			break;
		case TE_ADD:
			for (int i = 0; i < 3 && has_colour; i++) out[i] = p[i] + t[i];
			if (intensity) out[3] = p[3] + t[3];
			else if (has_alpha) out[3] = p[3] * t[3];
			break;
		}
		for (int i = 0; i < 4; i++)
			out[i] = te_clamp(out[i]);
		return;
	}
	// The combiners: the arguments (tables 3.21 and 3.22, with the
	// crossbar's rows), then the function (table 3.20), the scale and the clamp
	double arg[3][4];
	for (int a = 0; a < 3; a++) {
		const uint32 sources[2] = {u.src_rgb[a], u.src_alpha[a]};
		for (int part = 0; part < 2; part++) {
			const uint32 from = sources[part];
			const double *s = from == TE_TEXTURE || from == (uint32)(TE_TEXTURE0 + n) ? t
				: from == (uint32)(TE_TEXTURE0 + 1 - n) ? other
				: from == TE_CONSTANT ? k : from == TE_PRIMARY_COLOR ? primary : p;
			if (part == 0)
				for (int i = 0; i < 3; i++)
					arg[a][i] = u.op_rgb[a] == TE_SRC_COLOR ? s[i] : u.op_rgb[a] == TE_ONE_MINUS_SRC_COLOR ? 1 - s[i]
						: u.op_rgb[a] == TE_SRC_ALPHA ? s[3] : 1 - s[3];
			else
				arg[a][3] = u.op_alpha[a] == TE_SRC_ALPHA ? s[3] : 1 - s[3];
		}
	}
	double dot = 0;
	for (int i = 0; i < 3; i++)
		dot += 4 * (arg[0][i] - 0.5) * (arg[1][i] - 0.5);
	const bool dot_ext = u.f_rgb == TE_DOT3_RGB_EXT || u.f_rgb == TE_DOT3_RGBA_EXT;
	for (int i = 0; i < 4; i++) {
		const uint32 f = i < 3 ? u.f_rgb : u.f_alpha;
		const double a0 = arg[0][i], a1 = arg[1][i], a2 = arg[2][i];
		double v = 0;
		switch (f) {
		case TE_REPLACE: v = a0; break;
		case TE_MODULATE: v = a0 * a1; break;
		case TE_ADD: v = a0 + a1; break;
		case TE_ADD_SIGNED: v = a0 + a1 - 0.5; break;
		case TE_INTERPOLATE: v = a0 * a2 + a1 * (1 - a2); break;
		case TE_SUBTRACT: v = a0 - a1; break;
		default: v = dot; break;
		}
		// The EXT dot products are not scaled; the ARB ones are
		const int scale = i < 3 ? (dot_ext ? 1 : u.scale_rgb) : u.scale_alpha;
		out[i] = te_clamp(v * scale);
	}
	// GL_DOT3_RGBA puts the dot product in alpha too, whatever the alpha function
	if (u.f_rgb == TE_DOT3_RGBA_ARB || u.f_rgb == TE_DOT3_RGBA_EXT)
		out[3] = out[0];
}

// The fragment after both units, the colour sum and the fog. False if the
// alpha test takes it away.
static bool te_reference(const float *primary, const TeUnit *units, const TeAfter &after, double *out)
{
	double c[4], f[4];
	for (int i = 0; i < 4; i++)
		c[i] = f[i] = te_clamp(primary[i]);
	// A unit that is off, or whose texture is not complete, does nothing
	const bool valid[2] = {units[0].on && !units[0].incomplete, units[1].on && !units[1].incomplete};
	for (int n = 0; n < 2; n++) {
		if (!valid[n] || (units[n].mode == TE_DECAL && units[n].base != TE_RGB && units[n].base != TE_RGBA))
			continue;
		// Nor does one whose combiner takes the texture of such a unit
		// (ARB_texture_env_crossbar: its texture blending is as if disabled)
		if (te_refers(units[n], 1 - n) && !valid[1 - n])
			continue;
		double o[4];
		te_unit_result(units, n, f, c, o);
		memcpy(c, o, sizeof(o));
	}
	if (after.sum)
		for (int i = 0; i < 3; i++)
			c[i] = te_clamp(c[i] + after.secondary[i]);
	if (after.fog)
		for (int i = 0; i < 3; i++)
			c[i] = 0.5 * c[i] + 0.5 * after.fog_color[i];
	memcpy(out, c, sizeof(c));
	return !after.alpha_test || c[3] > 0.5;
}

// --- Drawing ---

static uint32 te_names[2];		// A texture for each unit

static void te_active(int n) { C(glActiveTextureARB, (uint32)(TE_TEXTURE0 + n)); }

static void te_view()
{
	te_active(1);
	C(glDisable, (uint32)TE_TEXTURE_2D);
	te_active(0);
	C(glDisable, (uint32)TE_TEXTURE_2D);
	C(glDisable, (uint32)TE_DEPTH_TEST); C(glDisable, (uint32)TE_LIGHTING); C(glDisable, (uint32)TE_BLEND_CAP);
	C(glDisable, (uint32)TE_ALPHA_TEST); C(glDisable, (uint32)TE_FOG); C(glDisable, (uint32)TE_COLOR_SUM);
	C(glMatrixMode, (uint32)TE_PROJECTION); C(glLoadIdentity);
	C(glMatrixMode, (uint32)TE_MODELVIEW); C(glLoadIdentity);
	C(glViewport, 0, 0, TE_W, TE_H);
	if (!te_names[0]) {
		const uint32 names = alloc(8);
		C(glGenTextures, 2, names);
		te_names[0] = ReadMacInt32(names);
		te_names[1] = ReadMacInt32(names + 4);
	}
}

// The units' textures and environments as u has them
static void te_set(const TeUnit *u)
{
	for (int n = 0; n < 2; n++) {
		te_active(n);
		if (!u[n].on) {
			C(glDisable, (uint32)TE_TEXTURE_2D);
			continue;
		}
		C(glEnable, (uint32)TE_TEXTURE_2D);
		C(glBindTexture, (uint32)TE_TEXTURE_2D, te_names[n]);
		// One texel; or, for a texture that is not complete, 2 by 2 of it
		// with a filter that needs the level below, which is not given
		const int size = u[n].incomplete ? 2 : 1;
		const uint32 data = alloc(16);
		for (int i = 0; i < 16; i++)
			*Mac2HostAddr(data + i) = u[n].texel[i & 3];
		C(glPixelStorei, (uint32)TE_UNPACK_ALIGNMENT, 1);
		C(glTexImage2D, (uint32)TE_TEXTURE_2D, 0, (int)u[n].base, size, size, 0, (uint32)TE_RGBA, (uint32)TE_UNSIGNED_BYTE, data);
		C(glTexParameteri, (uint32)TE_TEXTURE_2D, (uint32)TE_TEXTURE_MIN_FILTER,
			(int)(u[n].incomplete ? TE_NEAREST_MIPMAP_NEAREST : TE_NEAREST));
		C(glTexParameteri, (uint32)TE_TEXTURE_2D, (uint32)TE_TEXTURE_MAG_FILTER, (int)TE_NEAREST);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_TEXTURE_ENV_MODE, (int)u[n].mode);
		C(glTexEnvfv, (uint32)TE_TEXTURE_ENV, (uint32)TE_TEXTURE_ENV_COLOR,
			te_floats({u[n].constant[0], u[n].constant[1], u[n].constant[2], u[n].constant[3]}));
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)u[n].f_rgb);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (int)u[n].f_alpha);
		for (int k = 0; k < 3; k++) {
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), (int)u[n].src_rgb[k]);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), (int)u[n].src_alpha[k]);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_RGB + k), (int)u[n].op_rgb[k]);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)u[n].op_alpha[k]);
		}
		// One scale as an integer and one as a float: both are numbers
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, u[n].scale_rgb);
		C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, (float)u[n].scale_alpha);
	}
	te_active(0);
}

static void te_quad(float x0, float x1, float z)
{
	C(glBegin, (uint32)TE_QUADS);
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {-1, -1, 1, 1};
	for (int i = 0; i < 4; i++) {
		C(glTexCoord2f, 0.5f, 0.5f);
		C(glMultiTexCoord2fARB, (uint32)TE_TEXTURE1, 0.5f, 0.5f);
		C(glVertex3f, xs[i], ys[i], z);
	}
	C(glEnd);
}

static int te_cases = 0, te_wrong = 0;

// An 8 by 8 block of pixels of one colour, drawn with glDrawPixels at the
// window position (x, TE_H / 4), half way into the fog
static void te_block(int x, const float *rgba)
{
	const uint32 data = alloc(8 * 8 * 4);
	for (int i = 0; i < 8 * 8 * 4; i++)
		*Mac2HostAddr(data + i) = (uint8)(rgba[i & 3] * 255 + 0.5f);
	C(glTexCoord2f, 0.5f, 0.5f);
	C(glMultiTexCoord2fARB, (uint32)TE_TEXTURE1, 0.5f, 0.5f);
	C(glRasterPos3f, 2.0f * x / TE_W - 1, -0.5f, -0.5f);
	C(glPixelStorei, (uint32)TE_UNPACK_ALIGNMENT, 1);
	C(glDrawPixels, 8, 8, (uint32)TE_RGBA, (uint32)TE_UNSIGNED_BYTE, data);
}

// Draws the units over the window and compares with te_reference(): the
// colour in the left half, and the alpha in the right, where the quad is
// blended so that it leaves white times its alpha. With 'pixels' the
// fragments are those of glDrawPixels, in the colour 'primary', which is
// then a colour of bytes.
static void te_check(const char *what, const float *primary, const TeUnit *units, const TeAfter &after, int tolerance = 2,
	bool pixels = false)
{
	te_set(units);
	C(glColor4f, primary[0], primary[1], primary[2], primary[3]);
	if (after.sum) {
		C(glEnable, (uint32)TE_COLOR_SUM);
		C(glSecondaryColor3fEXT, after.secondary[0], after.secondary[1], after.secondary[2]);
	} else
		C(glDisable, (uint32)TE_COLOR_SUM);
	if (after.fog) {
		// Linear from 0 to 1, and the quad half way
		C(glEnable, (uint32)TE_FOG);
		C(glFogi, (uint32)TE_FOG_MODE, (int)TE_LINEAR);
		C(glFogf, (uint32)TE_FOG_START, 0.0f);
		C(glFogf, (uint32)TE_FOG_END, 1.0f);
		C(glFogfv, (uint32)TE_FOG_COLOR, te_floats({after.fog_color[0], after.fog_color[1], after.fog_color[2], 1}));
	} else
		C(glDisable, (uint32)TE_FOG);
	if (after.alpha_test) {
		C(glEnable, (uint32)TE_ALPHA_TEST);
		C(glAlphaFunc, (uint32)TE_GREATER, 0.5f);
	} else
		C(glDisable, (uint32)TE_ALPHA_TEST);
	C(glClearColor, 1.0f, 1.0f, 1.0f, 1.0f);
	C(glClear, (uint32)(TE_COLOR_BUFFER_BIT | TE_DEPTH_BUFFER_BIT));
	C(glDisable, (uint32)TE_BLEND_CAP);
	if (pixels)
		te_block(TE_W / 4 - 4, primary);
	else
		te_quad(-1, 0, -0.5f);
	C(glEnable, (uint32)TE_BLEND_CAP);
	C(glBlendFunc, (uint32)TE_ZERO, (uint32)TE_SRC_ALPHA);
	if (pixels)
		te_block(3 * TE_W / 4 - 4, primary);
	else
		te_quad(0, 1, -0.5f);
	C(glDisable, (uint32)TE_BLEND_CAP);

	double want[4];
	const bool drawn = te_reference(primary, units, after, want);
	te_cases++;
	// An alpha at the test's edge could fall either way
	if (after.alpha_test && want[3] > 0.49 && want[3] < 0.51)
		return;
	uint32 colour = 0xffffff, alpha = 0xffffff;
	if (drawn) {
		colour = 0;
		for (int i = 0; i < 3; i++)
			colour = colour << 8 | (uint32)(te_clamp(want[i]) * 255 + 0.5);
		alpha = (uint32)(te_clamp(want[3]) * 255 + 0.5) * 0x010101;
	}
	const int y = pixels ? TE_H / 4 + 4 : TE_H / 2;
	const uint32 got_colour = te_pixel(TE_W / 4, y), got_alpha = te_pixel(3 * TE_W / 4, y);
	bool ok = true;
	for (int shift = 0; shift < 24; shift += 8) {
		const int dc = (int)((got_colour >> shift) & 255) - (int)((colour >> shift) & 255);
		const int da = (int)((got_alpha >> shift) & 255) - (int)((alpha >> shift) & 255);
		if (dc < -tolerance || dc > tolerance || da < -tolerance || da > tolerance)
			ok = false;
	}
	if (!ok)
		te_wrong++;
	char detail[160];
	snprintf(detail, sizeof(detail), "colour %06x, wanted %06x; alpha %02x, wanted %02x", got_colour, colour, got_alpha & 255, alpha & 255);
	te_report(what, ok, detail);
}

static const char *te_name(uint32 e)
{
	switch (e) {
	case TE_MODULATE: return "MODULATE"; case TE_DECAL: return "DECAL"; case TE_BLEND: return "BLEND";
	case TE_REPLACE: return "REPLACE"; case TE_ADD: return "ADD"; case TE_COMBINE: return "COMBINE";
	case TE_ADD_SIGNED: return "ADD_SIGNED"; case TE_INTERPOLATE: return "INTERPOLATE"; case TE_SUBTRACT: return "SUBTRACT";
	case TE_DOT3_RGB_ARB: return "DOT3_RGB_ARB"; case TE_DOT3_RGBA_ARB: return "DOT3_RGBA_ARB";
	case TE_DOT3_RGB_EXT: return "DOT3_RGB_EXT"; case TE_DOT3_RGBA_EXT: return "DOT3_RGBA_EXT";
	case TE_TEXTURE0: return "TEXTURE0_ARB"; case TE_TEXTURE1: return "TEXTURE1_ARB";
	case TE_TEXTURE: return "TEXTURE"; case TE_CONSTANT: return "CONSTANT"; case TE_PRIMARY_COLOR: return "PRIMARY_COLOR";
	case TE_PREVIOUS: return "PREVIOUS"; case TE_SRC_COLOR: return "SRC_COLOR";
	case TE_ONE_MINUS_SRC_COLOR: return "ONE_MINUS_SRC_COLOR"; case TE_SRC_ALPHA: return "SRC_ALPHA";
	case TE_ONE_MINUS_SRC_ALPHA: return "ONE_MINUS_SRC_ALPHA";
	case TE_ALPHA: return "ALPHA"; case TE_RGB: return "RGB"; case TE_RGBA: return "RGBA"; case TE_LUMINANCE: return "LUMINANCE";
	case TE_LUMINANCE_ALPHA: return "LUMINANCE_ALPHA"; case TE_INTENSITY: return "INTENSITY";
	}
	return "?";
}

static const uint32 te_bases[6] = {TE_ALPHA, TE_LUMINANCE, TE_LUMINANCE_ALPHA, TE_INTENSITY, TE_RGB, TE_RGBA};
static const uint32 te_fixed[5] = {TE_REPLACE, TE_MODULATE, TE_DECAL, TE_BLEND, TE_ADD};
static const uint32 te_functions[10] = {TE_REPLACE, TE_MODULATE, TE_ADD, TE_ADD_SIGNED, TE_INTERPOLATE, TE_SUBTRACT,
	TE_DOT3_RGB_ARB, TE_DOT3_RGBA_ARB, TE_DOT3_RGB_EXT, TE_DOT3_RGBA_EXT};
static const uint32 te_sources[4] = {TE_TEXTURE, TE_CONSTANT, TE_PRIMARY_COLOR, TE_PREVIOUS};
static const uint32 te_operands[4] = {TE_SRC_COLOR, TE_ONE_MINUS_SRC_COLOR, TE_SRC_ALPHA, TE_ONE_MINUS_SRC_ALPHA};

static const float te_primary[4] = {0.8f, 0.4f, 0.6f, 0.7f};
static const float te_constant[4] = {0.3f, 0.9f, 0.5f, 0.4f};
static const TeAfter te_plain = {false, {0, 0, 0}, false, {0, 0, 0}, false};
static const TeAfter te_afters[5] = {
	{true, {0.3f, 0.1f, 0.5f}, false, {0, 0, 0}, false},		// The colour sum
	{false, {0, 0, 0}, true, {0.2f, 0.6f, 1.0f}, false},		// Fog
	{false, {0, 0, 0}, false, {0, 0, 0}, true},					// The alpha test
	{true, {0.3f, 0.1f, 0.5f}, true, {0.2f, 0.6f, 1.0f}, false},	// The sum, then fog
	{true, {0.3f, 0.1f, 0.5f}, true, {0.2f, 0.6f, 1.0f}, true}
};
static const char *const te_after_names[5] = {"the colour sum", "fog", "the alpha test", "the sum and fog", "the sum, fog and the alpha test"};

static TeUnit te_combiner(uint32 base, uint32 rgba, uint32 f_rgb, uint32 f_alpha)
{
	TeUnit u = te_unit(base, rgba, TE_COMBINE);
	memcpy(u.constant, te_constant, sizeof(u.constant));
	u.f_rgb = f_rgb;
	u.f_alpha = f_alpha;
	return u;
}

static uint32 te_seed = 12345;
static uint32 te_random(uint32 n)
{
	te_seed = te_seed * 1664525u + 1013904223u;
	return (te_seed >> 8) % n;
}

static TeUnit te_random_unit()
{
	TeUnit u = te_unit(te_bases[te_random(6)], 0, te_random(3) ? TE_COMBINE : te_fixed[te_random(5)]);
	for (int i = 0; i < 4; i++) {
		u.texel[i] = (uint8)te_random(256);
		u.constant[i] = te_random(256) / 255.0f;
	}
	u.f_rgb = te_functions[te_random(10)];
	u.f_alpha = te_functions[te_random(6)];
	for (int k = 0; k < 3; k++) {
		u.src_rgb[k] = te_sources[te_random(4)];
		u.src_alpha[k] = te_sources[te_random(4)];
		u.op_rgb[k] = te_operands[te_random(4)];
		u.op_alpha[k] = te_operands[2 + te_random(2)];
	}
	u.scale_rgb = 1 << te_random(3);
	u.scale_alpha = 1 << te_random(3);
	u.on = te_random(5) != 0;
	return u;
}

// --- The pictures ---

// The older environments, for every base format, on unit 0 and on unit 1
// after a unit 0 that modulates; then with what comes after
static void te_fixed_pictures()
{
	char what[160];
	for (int m = 0; m < 5; m++)
		for (int b = 0; b < 6; b++) {
			TeUnit u[2] = {te_unit(te_bases[b], 0x40c08060, te_fixed[m]), te_off()};
			memcpy(u[0].constant, te_constant, sizeof(te_constant));
			snprintf(what, sizeof(what), "GL_%s, a GL_%s texture, unit 0", te_name(te_fixed[m]), te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
			u[1] = u[0];
			u[0] = te_unit(TE_RGBA, 0xc0e0a0d0, TE_MODULATE);
			snprintf(what, sizeof(what), "GL_%s, a GL_%s texture, unit 1", te_name(te_fixed[m]), te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
			u[0].on = false;
			snprintf(what, sizeof(what), "GL_%s, a GL_%s texture, unit 1 alone", te_name(te_fixed[m]), te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
		}
	for (int m = 0; m < 5; m++)
		for (int k = 0; k < 5; k++) {
			TeUnit u[2] = {te_unit(TE_RGBA, 0x40c080c0, te_fixed[m]), te_off()};
			memcpy(u[0].constant, te_constant, sizeof(te_constant));
			snprintf(what, sizeof(what), "GL_%s on unit 0, then %s", te_name(te_fixed[m]), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
			u[1] = u[0];
			u[0] = te_unit(TE_RGBA, 0xc0e0a0d0, TE_MODULATE);
			snprintf(what, sizeof(what), "GL_%s on unit 1, then %s", te_name(te_fixed[m]), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
			u[0].on = false;
			snprintf(what, sizeof(what), "GL_%s on unit 1 alone, then %s", te_name(te_fixed[m]), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
		}
}

static void te_combine_pictures()
{
	char what[200];
	const uint32 texel = 0x40c08060, texel1 = 0xa03060b0;
	// Every function, with every scale, on the default arguments but the
	// third, which is the constant's alpha
	for (int f = 0; f < 10; f++)
		for (int scale = 1; scale <= 4; scale *= 2) {
			TeUnit u[2] = {te_combiner(TE_RGBA, texel, te_functions[f], f < 6 ? te_functions[f] : TE_REPLACE), te_off()};
			u[0].scale_rgb = u[0].scale_alpha = scale;
			snprintf(what, sizeof(what), "GL_%s times %d", te_name(te_functions[f]), scale);
			te_check(what, te_primary, u, te_plain);
			// Scales that differ, and unit 1 doing it to what unit 0 left
			u[1] = u[0];
			u[1].texel[0] = 0xa0; u[1].texel[1] = 0x30; u[1].texel[2] = 0x60; u[1].texel[3] = 0xb0;
			u[1].scale_alpha = scale == 4 ? 1 : scale * 2;
			u[0] = te_unit(TE_RGBA, 0xc0e0a0d0, TE_MODULATE);
			snprintf(what, sizeof(what), "GL_%s times %d (alpha %d) on unit 1", te_name(te_functions[f]), scale, u[1].scale_alpha);
			te_check(what, te_primary, u, te_plain);
		}
	// Every source through every operand, as each of the three arguments
	for (int n = 0; n < 3; n++)
		for (int s = 0; s < 4; s++)
			for (int o = 0; o < 4; o++) {
				const uint32 f = n == 0 ? TE_REPLACE : n == 1 ? TE_SUBTRACT : TE_INTERPOLATE;
				TeUnit u[2] = {te_unit(TE_RGBA, 0xc0e0a0d0, TE_ADD), te_combiner(TE_RGBA, texel1, f, f)};
				u[1].src_rgb[n] = u[1].src_alpha[n] = te_sources[s];
				u[1].op_rgb[n] = te_operands[o];
				u[1].op_alpha[n] = te_operands[2 + (o & 1)];
				if (n == 1) {		// Something to take it from
					u[1].src_rgb[0] = u[1].src_alpha[0] = TE_CONSTANT;
					u[1].op_rgb[0] = TE_ONE_MINUS_SRC_COLOR;
					u[1].op_alpha[0] = TE_ONE_MINUS_SRC_ALPHA;
				}
				snprintf(what, sizeof(what), "argument %d: GL_%s through GL_%s, unit 1", n, te_name(te_sources[s]), te_name(te_operands[o]));
				te_check(what, te_primary, u, te_plain);
				// On unit 0, where GL_PREVIOUS is the fragment's colour
				u[0] = u[1];
				u[0].texel[0] = 0x40; u[0].texel[1] = 0xc0; u[0].texel[2] = 0x80; u[0].texel[3] = 0x60;
				u[1].on = false;
				snprintf(what, sizeof(what), "argument %d: GL_%s through GL_%s, unit 0", n, te_name(te_sources[s]), te_name(te_operands[o]));
				te_check(what, te_primary, u, te_plain);
			}
	// The texture as a source, for every base format (table 3.23)
	for (int b = 0; b < 6; b++)
		for (int n = 0; n < 2; n++) {
			TeUnit u[2] = {te_combiner(te_bases[b], texel, TE_REPLACE, TE_REPLACE), te_off()};
			if (n) {
				u[1] = u[0];
				u[0] = te_unit(TE_RGBA, 0xc0e0a0d0, TE_MODULATE);
			}
			snprintf(what, sizeof(what), "a GL_%s texture as the source, unit %d", te_name(te_bases[b]), n);
			te_check(what, te_primary, u, te_plain);
			u[n].f_rgb = u[n].f_alpha = TE_ADD;
			u[n].op_rgb[0] = TE_ONE_MINUS_SRC_COLOR;
			snprintf(what, sizeof(what), "one minus a GL_%s texture, added, unit %d", te_name(te_bases[b]), n);
			te_check(what, te_primary, u, te_plain);
		}
	// A combiner on one unit and an older environment on the other, both ways
	for (int m = 0; m < 5; m++) {
		TeUnit u[2] = {te_combiner(TE_RGBA, texel, TE_ADD_SIGNED, TE_INTERPOLATE), te_unit(TE_RGBA, texel1, te_fixed[m])};
		memcpy(u[1].constant, te_constant, sizeof(te_constant));
		snprintf(what, sizeof(what), "a combiner, then GL_%s", te_name(te_fixed[m]));
		te_check(what, te_primary, u, te_plain);
		const TeUnit swap = u[0];
		u[0] = u[1];
		u[1] = swap;
		u[1].src_rgb[2] = TE_PRIMARY_COLOR;
		snprintf(what, sizeof(what), "GL_%s, then a combiner", te_name(te_fixed[m]));
		te_check(what, te_primary, u, te_plain);
	}
	// What comes after: with one unit and with two
	for (int k = 0; k < 5; k++)
		for (int f = 0; f < 10; f += 3) {
			TeUnit u[2] = {te_combiner(TE_RGBA, texel, te_functions[f], f < 6 ? te_functions[f] : TE_ADD), te_off()};
			u[0].scale_alpha = 2;
			snprintf(what, sizeof(what), "GL_%s, then %s", te_name(te_functions[f]), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
			u[1] = te_combiner(TE_LUMINANCE_ALPHA, texel1, TE_INTERPOLATE, TE_SUBTRACT);
			u[1].src_alpha[0] = TE_PRIMARY_COLOR;
			u[1].src_alpha[1] = TE_TEXTURE;
			snprintf(what, sizeof(what), "GL_%s and a second combiner, then %s", te_name(te_functions[f]), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
			u[0].on = false;
			snprintf(what, sizeof(what), "a combiner on unit 1 alone, then %s (%d)", te_after_names[k], f);
			te_check(what, te_primary, u, te_afters[k]);
		}
	// The fragments of glDrawPixels go through the units like any other
	// (OpenGL 1.2.1, 3.6.4), with the pixel's colour as the fragment's
	static const float block[4] = {204 / 255.0f, 102 / 255.0f, 153 / 255.0f, 178 / 255.0f};
	for (int k = -1; k < 5; k++) {
		const TeAfter &after = k < 0 ? te_plain : te_afters[k];
		TeUnit u[2] = {te_combiner(TE_RGBA, texel, TE_INTERPOLATE, TE_ADD_SIGNED), te_off()};
		u[0].src_rgb[1] = TE_PRIMARY_COLOR;
		snprintf(what, sizeof(what), "glDrawPixels through a combiner%s%s", k < 0 ? "" : ", then ", k < 0 ? "" : te_after_names[k]);
		te_check(what, block, u, after, 2, true);
		u[1] = te_combiner(TE_LUMINANCE_ALPHA, texel1, TE_SUBTRACT, TE_MODULATE);
		u[1].src_rgb[0] = TE_PRIMARY_COLOR;
		snprintf(what, sizeof(what), "glDrawPixels through two combiners%s%s", k < 0 ? "" : ", then ", k < 0 ? "" : te_after_names[k]);
		te_check(what, block, u, after, 2, true);
		u[0] = te_unit(TE_RGBA, 0xc0e0a0d0, TE_ADD);
		u[1] = te_unit(TE_RGBA, texel1, TE_MODULATE);
		snprintf(what, sizeof(what), "glDrawPixels through GL_ADD and GL_MODULATE%s%s", k < 0 ? "" : ", then ", k < 0 ? "" : te_after_names[k]);
		te_check(what, block, u, after, 2, true);
		u[0].on = false;
		u[1] = te_combiner(TE_RGBA, texel1, TE_MODULATE, TE_REPLACE);
		u[1].scale_rgb = 2;
		snprintf(what, sizeof(what), "glDrawPixels through a combiner on unit 1 alone%s%s", k < 0 ? "" : ", then ", k < 0 ? "" : te_after_names[k]);
		te_check(what, block, u, after, 2, true);
	}
	// Anything with anything
	for (int i = 0; i < 400; i++) {
		TeUnit u[2] = {te_random_unit(), te_random_unit()};
		float primary[4];
		for (int k = 0; k < 4; k++)
			primary[k] = te_random(256) / 255.0f;
		TeAfter after = te_afters[te_random(5)];
		if (te_random(2))
			after = te_plain;
		snprintf(what, sizeof(what), "mixed case %d: unit 0 %s GL_%s (GL_%s, GL_%s), unit 1 %s GL_%s (GL_%s, GL_%s)", i,
			u[0].on ? "on" : "off", te_name(u[0].mode), te_name(u[0].f_rgb), te_name(u[0].f_alpha),
			u[1].on ? "on" : "off", te_name(u[1].mode), te_name(u[1].f_rgb), te_name(u[1].f_alpha));
		te_check(what, primary, u, after);
	}
}

// Another unit's texture as a source (ARB_texture_env_crossbar)
static TeUnit te_random_crossbar_unit()
{
	static const uint32 sources[6] = {TE_TEXTURE, TE_CONSTANT, TE_PRIMARY_COLOR, TE_PREVIOUS, TE_TEXTURE0, TE_TEXTURE1};
	TeUnit u = te_random_unit();
	for (int k = 0; k < 3; k++) {
		u.src_rgb[k] = sources[te_random(6)];
		u.src_alpha[k] = sources[te_random(6)];
	}
	u.incomplete = te_random(8) == 0;
	return u;
}

static void te_crossbar_pictures()
{
	char what[240];
	const uint32 texel[2] = {0x40c08060, 0xa03060b0};
	// The other unit's texture as each argument, through every operand, on
	// each unit; the other unit modulates
	for (int n = 0; n < 2; n++)
		for (int k = 0; k < 3; k++)
			for (int o = 0; o < 4; o++) {
				const uint32 f = k == 0 ? TE_REPLACE : k == 1 ? TE_SUBTRACT : TE_INTERPOLATE;
				TeUnit u[2];
				u[n] = te_combiner(TE_RGBA, texel[n], f, f);
				u[1 - n] = te_unit(TE_RGBA, texel[1 - n], TE_MODULATE);
				u[n].src_rgb[k] = u[n].src_alpha[k] = TE_TEXTURE0 + 1 - n;
				u[n].op_rgb[k] = te_operands[o];
				u[n].op_alpha[k] = te_operands[2 + (o & 1)];
				if (k == 1) {		// Something to take it from
					u[n].src_rgb[0] = u[n].src_alpha[0] = TE_CONSTANT;
					u[n].op_rgb[0] = TE_ONE_MINUS_SRC_COLOR;
					u[n].op_alpha[0] = TE_ONE_MINUS_SRC_ALPHA;
				}
				snprintf(what, sizeof(what), "unit %d, argument %d: GL_%s through GL_%s", n, k, te_name(TE_TEXTURE0 + 1 - n),
					te_name(te_operands[o]));
				te_check(what, te_primary, u, te_plain);
			}
	// Its colour for the colour and the unit's own alpha for alpha, and the other way
	for (int n = 0; n < 2; n++)
		for (int way = 0; way < 2; way++) {
			TeUnit u[2];
			u[n] = te_combiner(TE_RGBA, texel[n], TE_REPLACE, TE_REPLACE);
			u[1 - n] = te_unit(TE_RGBA, texel[1 - n], TE_REPLACE);
			(way ? u[n].src_alpha[0] : u[n].src_rgb[0]) = TE_TEXTURE0 + 1 - n;
			snprintf(what, sizeof(what), "unit %d: GL_%s for %s only", n, te_name(TE_TEXTURE0 + 1 - n), way ? "alpha" : "the colour");
			te_check(what, te_primary, u, te_plain);
		}
	// The other unit's texture for every base format (table 3.23): what a
	// format lacks is black, and an alpha of one
	for (int n = 0; n < 2; n++)
		for (int b = 0; b < 6; b++) {
			TeUnit u[2];
			u[n] = te_combiner(TE_RGBA, texel[n], TE_REPLACE, TE_REPLACE);
			u[1 - n] = te_unit(te_bases[b], texel[1 - n], TE_MODULATE);
			u[n].src_rgb[0] = u[n].src_alpha[0] = TE_TEXTURE0 + 1 - n;
			snprintf(what, sizeof(what), "unit %d: GL_%s, a GL_%s texture", n, te_name(TE_TEXTURE0 + 1 - n), te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
			u[n].f_rgb = u[n].f_alpha = TE_ADD;
			u[n].op_rgb[0] = TE_ONE_MINUS_SRC_COLOR;
			u[n].src_rgb[1] = u[n].src_alpha[1] = TE_TEXTURE;		// Its own, of another format, beside it
			snprintf(what, sizeof(what), "unit %d: one minus GL_%s, a GL_%s texture, plus its own", n, te_name(TE_TEXTURE0 + 1 - n),
				te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
			// The unit's own format lacking, the other's whole
			u[n].base = te_bases[b];
			u[1 - n].base = TE_RGBA;
			snprintf(what, sizeof(what), "unit %d: one minus GL_%s plus its own GL_%s texture", n, te_name(TE_TEXTURE0 + 1 - n),
				te_name(te_bases[b]));
			te_check(what, te_primary, u, te_plain);
		}
	// A unit's own texture by its number is its GL_TEXTURE
	for (int n = 0; n < 2; n++) {
		TeUnit u[2] = {te_combiner(TE_RGBA, texel[0], TE_ADD_SIGNED, TE_MODULATE), te_combiner(TE_LUMINANCE_ALPHA, texel[1], TE_SUBTRACT, TE_ADD)};
		u[n].src_rgb[0] = u[n].src_alpha[0] = TE_TEXTURE0 + n;
		snprintf(what, sizeof(what), "unit %d: GL_%s is its own texture", n, te_name(TE_TEXTURE0 + n));
		te_check(what, te_primary, u, te_plain);
	}
	// Each takes the other's, and both in one function
	{
		TeUnit u[2] = {te_combiner(TE_RGBA, texel[0], TE_REPLACE, TE_REPLACE), te_combiner(TE_RGBA, texel[1], TE_REPLACE, TE_REPLACE)};
		u[0].src_rgb[0] = u[0].src_alpha[0] = TE_TEXTURE1;
		u[1].src_rgb[0] = u[1].src_alpha[0] = TE_TEXTURE0;
		te_check("the units take each other's texture", te_primary, u, te_plain);
		u[0] = te_combiner(TE_RGBA, texel[0], TE_INTERPOLATE, TE_INTERPOLATE);
		u[0].src_rgb[0] = u[0].src_alpha[0] = TE_TEXTURE0;
		u[0].src_rgb[1] = u[0].src_alpha[1] = TE_TEXTURE1;
		u[0].src_rgb[2] = u[0].src_alpha[2] = TE_PRIMARY_COLOR;
		u[1] = te_combiner(TE_LUMINANCE_ALPHA, texel[1], TE_ADD_SIGNED, TE_SUBTRACT);
		u[1].src_rgb[1] = TE_TEXTURE0;
		u[1].src_alpha[1] = TE_TEXTURE0;
		u[1].src_rgb[0] = u[1].src_alpha[0] = TE_PREVIOUS;
		u[1].scale_rgb = 2;
		te_check("unit 0 blends the two textures, unit 1 adds unit 0's again", te_primary, u, te_plain);
		// The same in three dot products
		u[0].f_rgb = TE_DOT3_RGB_ARB;
		u[1].f_rgb = TE_DOT3_RGBA_ARB;
		te_check("the dot product of the two textures, then of that and unit 0's", te_primary, u, te_plain);
	}
	// With an older environment on the unit whose texture is taken, each
	// of them, both ways
	for (int m = 0; m < 5; m++)
		for (int n = 0; n < 2; n++) {
			TeUnit u[2];
			u[n] = te_combiner(TE_RGBA, texel[n], TE_INTERPOLATE, TE_ADD);
			u[n].src_rgb[2] = u[n].src_alpha[1] = TE_TEXTURE0 + 1 - n;
			u[n].op_rgb[2] = TE_SRC_COLOR;
			u[1 - n] = te_unit(TE_RGBA, texel[1 - n], te_fixed[m]);
			memcpy(u[1 - n].constant, te_constant, sizeof(te_constant));
			snprintf(what, sizeof(what), "unit %d takes GL_%s, and unit %d is GL_%s", n, te_name(TE_TEXTURE0 + 1 - n), 1 - n, te_name(te_fixed[m]));
			te_check(what, te_primary, u, te_plain);
		}

	// A unit whose combiner takes the texture of a unit that is off, or
	// whose texture is not complete, blends nothing (the text's issue 3)
	for (int n = 0; n < 2; n++)
		for (int why = 0; why < 2; why++)
			for (int part = 0; part < 3; part++) {
				TeUnit u[2];
				u[n] = te_combiner(TE_RGBA, texel[n], TE_ADD, TE_ADD);
				u[1 - n] = te_unit(TE_RGBA, texel[1 - n], TE_REPLACE);
				if (why)
					u[1 - n].incomplete = true;
				else
					u[1 - n].on = false;
				if (part != 1)
					u[n].src_rgb[1] = TE_TEXTURE0 + 1 - n;
				if (part != 0)
					u[n].src_alpha[1] = TE_TEXTURE0 + 1 - n;
				snprintf(what, sizeof(what), "unit %d takes GL_%s for %s, and unit %d %s: unit %d blends nothing", n,
					te_name(TE_TEXTURE0 + 1 - n), part == 0 ? "the colour" : part == 1 ? "alpha" : "both", 1 - n,
					why ? "has no complete texture" : "is off", n);
				te_check(what, te_primary, u, te_plain);
			}
	for (int n = 0; n < 2; n++) {
		// The reading taken here: an argument the function does not take is no reference
		TeUnit u[2];
		u[n] = te_combiner(TE_RGBA, texel[n], TE_REPLACE, TE_MODULATE);
		u[1 - n] = te_off();
		u[n].src_rgb[1] = u[n].src_rgb[2] = u[n].src_alpha[2] = TE_TEXTURE0 + 1 - n;
		snprintf(what, sizeof(what), "unit %d names GL_%s only in arguments its functions do not take, unit %d off: it blends", n,
			te_name(TE_TEXTURE0 + 1 - n), 1 - n);
		te_check(what, te_primary, u, te_plain);
		u[n].f_rgb = TE_DOT3_RGBA_ARB;
		u[n].src_rgb[1] = TE_CONSTANT;
		u[n].src_alpha[0] = u[n].src_alpha[1] = TE_TEXTURE0 + 1 - n;
		snprintf(what, sizeof(what), "unit %d: GL_DOT3_RGBA and GL_%s only for alpha, unit %d off: it blends", n,
			te_name(TE_TEXTURE0 + 1 - n), 1 - n);
		te_check(what, te_primary, u, te_plain);
		// An older environment has no sources: what was left in them counts for nothing
		u[n] = te_combiner(TE_RGBA, texel[n], TE_ADD, TE_ADD);
		u[n].src_rgb[0] = u[n].src_alpha[0] = TE_TEXTURE0 + 1 - n;
		u[n].mode = TE_MODULATE;
		snprintf(what, sizeof(what), "unit %d is GL_MODULATE with GL_%s left in its sources, unit %d off: it modulates", n,
			te_name(TE_TEXTURE0 + 1 - n), 1 - n);
		te_check(what, te_primary, u, te_plain);
		// A unit that draws nothing itself (GL_DECAL without colour) is on,
		// with a texture: the other can take it
		u[n] = te_combiner(TE_RGBA, texel[n], TE_ADD, TE_MODULATE);
		u[n].src_rgb[1] = u[n].src_alpha[1] = TE_TEXTURE0 + 1 - n;
		u[1 - n] = te_unit(TE_LUMINANCE_ALPHA, texel[1 - n], TE_DECAL);
		snprintf(what, sizeof(what), "unit %d takes GL_%s, and unit %d is GL_DECAL on a texture without colour", n,
			te_name(TE_TEXTURE0 + 1 - n), 1 - n);
		te_check(what, te_primary, u, te_plain);
	}
	// What comes after, and the fragments of glDrawPixels
	static const float block[4] = {204 / 255.0f, 102 / 255.0f, 153 / 255.0f, 178 / 255.0f};
	for (int k = 0; k < 5; k++)
		for (int n = 0; n < 2; n++) {
			TeUnit u[2];
			u[n] = te_combiner(TE_RGBA, texel[n], TE_INTERPOLATE, TE_ADD_SIGNED);
			u[n].src_rgb[1] = u[n].src_alpha[0] = TE_TEXTURE0 + 1 - n;
			u[n].scale_alpha = 2;
			u[1 - n] = te_combiner(TE_LUMINANCE_ALPHA, texel[1 - n], TE_MODULATE, TE_REPLACE);
			snprintf(what, sizeof(what), "unit %d takes GL_%s, then %s", n, te_name(TE_TEXTURE0 + 1 - n), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
			snprintf(what, sizeof(what), "glDrawPixels, unit %d takes GL_%s, then %s", n, te_name(TE_TEXTURE0 + 1 - n), te_after_names[k]);
			te_check(what, block, u, te_afters[k], 2, true);
			u[1 - n].on = false;
			snprintf(what, sizeof(what), "unit %d takes GL_%s of a unit that is off, then %s", n, te_name(TE_TEXTURE0 + 1 - n), te_after_names[k]);
			te_check(what, te_primary, u, te_afters[k]);
		}
	// Anything with anything
	for (int i = 0; i < 400; i++) {
		TeUnit u[2] = {te_random_crossbar_unit(), te_random_crossbar_unit()};
		float primary[4];
		for (int k = 0; k < 4; k++)
			primary[k] = te_random(256) / 255.0f;
		TeAfter after = te_afters[te_random(5)];
		if (te_random(2))
			after = te_plain;
		snprintf(what, sizeof(what), "crossbar case %d: unit 0 %s GL_%s (GL_%s, GL_%s), unit 1 %s GL_%s (GL_%s, GL_%s)", i,
			!u[0].on ? "off" : u[0].incomplete ? "incomplete" : "on", te_name(u[0].mode), te_name(u[0].f_rgb), te_name(u[0].f_alpha),
			!u[1].on ? "off" : u[1].incomplete ? "incomplete" : "on", te_name(u[1].mode), te_name(u[1].f_rgb), te_name(u[1].f_alpha));
		te_check(what, primary, u, after);
	}
}

// --- The state: defaults, what is kept and given back, errors ---

static int te_env_int(uint32 pname)
{
	const uint32 at = alloc(16);
	WriteMacInt32(at, 0xdeadbeef);
	C(glGetTexEnviv, (uint32)TE_TEXTURE_ENV, pname, at);
	return (int32)ReadMacInt32(at);
}
static float te_env_float(uint32 pname)
{
	const uint32 at = alloc(16);
	WriteMacInt32(at, 0xdeadbeef);
	C(glGetTexEnvfv, (uint32)TE_TEXTURE_ENV, pname, at);
	return te_float_at(at);
}

static void te_state(const char *what, bool ok) { te_report(what, ok, ""); }
static void te_error(const char *what, uint32 want)
{
	const uint32 got = C(glGetError);
	char detail[64];
	snprintf(detail, sizeof(detail), "error %#x, wanted %#x", got, want);
	te_report(what, got == want, detail);
}

// A unit's sixteen values as a new context has them (the extensions' "New State")
static bool te_defaults()
{
	bool ok = te_env_int(TE_COMBINE_RGB) == TE_MODULATE && te_env_int(TE_COMBINE_ALPHA) == TE_MODULATE
		&& te_env_float(TE_RGB_SCALE) == 1 && te_env_float(TE_ALPHA_SCALE) == 1;
	static const uint32 sources[3] = {TE_TEXTURE, TE_PREVIOUS, TE_CONSTANT};
	for (int k = 0; k < 3; k++)
		ok = ok && te_env_int(TE_SOURCE0_RGB + k) == (int)sources[k] && te_env_int(TE_SOURCE0_ALPHA + k) == (int)sources[k]
			&& te_env_int(TE_OPERAND0_RGB + k) == (k < 2 ? TE_SRC_COLOR : TE_SRC_ALPHA)
			&& te_env_int(TE_OPERAND0_ALPHA + k) == TE_SRC_ALPHA;
	return ok;
}

static void te_state_tests()
{
	char what[160];
	C(glGetError);
	for (int n = 0; n < 2; n++) {
		te_active(n);
		snprintf(what, sizeof(what), "unit %d: the combiner's values as a new context has them", n);
		te_state(what, te_defaults());
	}
	te_error("...and asking gave no error", 0);
	te_active(0);

	// Each value is kept and given back, as an integer and as a float
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_TEXTURE_ENV_MODE, (int)TE_COMBINE);
	te_state("GL_COMBINE is an environment", te_env_int(TE_TEXTURE_ENV_MODE) == TE_COMBINE);
	bool ok = true;
	for (int f = 0; f < 10; f++) {
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)te_functions[f]);
		ok = ok && te_env_int(TE_COMBINE_RGB) == (int)te_functions[f] && te_env_float(TE_COMBINE_RGB) == (float)te_functions[f];
		if (f < 6) {
			C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (float)te_functions[f]);
			ok = ok && te_env_int(TE_COMBINE_ALPHA) == (int)te_functions[f];
		}
	}
	te_state("every function is taken and given back", ok);
	te_error("...without an error", 0);
	ok = true;
	for (int k = 0; k < 3; k++)
		for (int s = 0; s < 4; s++) {
			const uint32 v = alloc(4);
			WriteMacInt32(v, te_sources[s]);
			C(glTexEnviv, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), v);
			C(glTexEnvfv, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), te_floats({(float)te_sources[3 - s]}));
			ok = ok && te_env_int(TE_SOURCE0_RGB + k) == (int)te_sources[s] && te_env_int(TE_SOURCE0_ALPHA + k) == (int)te_sources[3 - s];
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_RGB + k), (int)te_operands[s]);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)te_operands[2 + (s & 1)]);
			ok = ok && te_env_int(TE_OPERAND0_RGB + k) == (int)te_operands[s]
				&& te_env_int(TE_OPERAND0_ALPHA + k) == (int)te_operands[2 + (s & 1)];
		}
	te_state("every source and operand of every argument is taken and given back", ok);
	te_error("...without an error", 0);
	// A unit's texture by the unit's number, its own or the other's (ARB_texture_env_crossbar)
	ok = true;
	for (int n = 0; n < 2; n++) {
		te_active(n);
		for (int k = 0; k < 3; k++)
			for (int m = 0; m < 2; m++) {
				const uint32 v = alloc(4);
				WriteMacInt32(v, TE_TEXTURE0 + m);
				C(glTexEnviv, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), v);
				C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), (float)(TE_TEXTURE1 - m));
				ok = ok && te_env_int(TE_SOURCE0_RGB + k) == TE_TEXTURE0 + m && te_env_int(TE_SOURCE0_ALPHA + k) == TE_TEXTURE1 - m
					&& te_env_float(TE_SOURCE0_RGB + k) == (float)(TE_TEXTURE0 + m);
			}
		for (int k = 0; k < 3; k++) {		// As they were: unit 0 as the loop above left it, unit 1 as new
			static const uint32 sources[3] = {TE_TEXTURE, TE_PREVIOUS, TE_CONSTANT};
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), (int)(n ? sources[k] : te_sources[3]));
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), (int)(n ? sources[k] : te_sources[0]));
		}
	}
	te_active(0);
	te_state("GL_TEXTURE0_ARB and GL_TEXTURE1_ARB are sources of every argument, on both units", ok);
	te_error("...without an error", 0);
	ok = true;
	for (int scale = 1; scale <= 4; scale *= 2) {
		C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, (float)scale);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, 4 / scale);
		ok = ok && te_env_float(TE_RGB_SCALE) == scale && te_env_int(TE_RGB_SCALE) == scale && te_env_float(TE_ALPHA_SCALE) == 4 / scale;
	}
	te_state("the scales 1, 2 and 4 are taken and given back", ok);
	te_error("...without an error", 0);

	// The errors the texts list; a refused value changes nothing
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)TE_ADD_SIGNED);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (int)TE_SUBTRACT);
	static const uint32 bad_function[5] = {TE_DECAL, TE_BLEND, TE_COMBINE, TE_TEXTURE, TE_TEXTURE0};
	for (int i = 0; i < 5; i++) {
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)bad_function[i]);
		snprintf(what, sizeof(what), "GL_COMBINE_RGB %#x: GL_INVALID_ENUM", bad_function[i]);
		te_error(what, TE_INVALID_ENUM);
		C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (float)bad_function[i]);
		snprintf(what, sizeof(what), "GL_COMBINE_ALPHA %#x: GL_INVALID_ENUM", bad_function[i]);
		te_error(what, TE_INVALID_ENUM);
	}
	// The dot products are functions of the colour only (ARB_texture_env_dot3's errors)
	for (int f = 6; f < 10; f++) {
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (int)te_functions[f]);
		snprintf(what, sizeof(what), "GL_COMBINE_ALPHA GL_%s: GL_INVALID_ENUM", te_name(te_functions[f]));
		te_error(what, TE_INVALID_ENUM);
	}
	te_state("...and the functions stayed", te_env_int(TE_COMBINE_RGB) == TE_ADD_SIGNED && te_env_int(TE_COMBINE_ALPHA) == TE_SUBTRACT);
	// GL_TEXTURE2_ARB and above name units there are none of (ARB_texture_env_crossbar's errors)
	static const uint32 bad_source[4] = {TE_SRC_COLOR, TE_TEXTURE2, TE_TEXTURE31, TE_COMBINE};
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < 4; i++) {
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), (int)TE_PRIMARY_COLOR);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), (int)bad_source[i]);
			snprintf(what, sizeof(what), "GL_SOURCE%d_RGB %#x: GL_INVALID_ENUM", k, bad_source[i]);
			te_error(what, TE_INVALID_ENUM);
			const uint32 v = alloc(4);
			WriteMacInt32(v, bad_source[i]);
			C(glTexEnviv, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), v);
			snprintf(what, sizeof(what), "GL_SOURCE%d_ALPHA %#x: GL_INVALID_ENUM", k, bad_source[i]);
			te_error(what, TE_INVALID_ENUM);
			snprintf(what, sizeof(what), "...and GL_SOURCE%d_RGB stayed", k);
			te_state(what, te_env_int(TE_SOURCE0_RGB + k) == TE_PRIMARY_COLOR);
		}
	static const uint32 bad_operand[4] = {TE_ZERO, 0x0304, TE_TEXTURE, TE_TEXTURE1};		// 0x0304 is GL_DST_ALPHA
	for (int k = 0; k < 3; k++) {
		for (int i = 0; i < 4; i++) {
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_RGB + k), (int)bad_operand[i]);
			snprintf(what, sizeof(what), "GL_OPERAND%d_RGB %#x: GL_INVALID_ENUM", k, bad_operand[i]);
			te_error(what, TE_INVALID_ENUM);
			C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)bad_operand[i]);
			snprintf(what, sizeof(what), "GL_OPERAND%d_ALPHA %#x: GL_INVALID_ENUM", k, bad_operand[i]);
			te_error(what, TE_INVALID_ENUM);
		}
		// An alpha argument has no colour to take
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)TE_SRC_COLOR);
		snprintf(what, sizeof(what), "GL_OPERAND%d_ALPHA GL_SRC_COLOR: GL_INVALID_ENUM", k);
		te_error(what, TE_INVALID_ENUM);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)TE_ONE_MINUS_SRC_COLOR);
		snprintf(what, sizeof(what), "GL_OPERAND%d_ALPHA GL_ONE_MINUS_SRC_COLOR: GL_INVALID_ENUM", k);
		te_error(what, TE_INVALID_ENUM);
	}
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, 2);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, 4);
	static const float bad_scale[5] = {0, 3, 8, 1.5f, -1};
	for (int i = 0; i < 5; i++) {
		C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, bad_scale[i]);
		snprintf(what, sizeof(what), "GL_RGB_SCALE %g: GL_INVALID_VALUE", bad_scale[i]);
		te_error(what, TE_INVALID_VALUE);
		C(glTexEnvfv, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, te_floats({bad_scale[i]}));
		snprintf(what, sizeof(what), "GL_ALPHA_SCALE %g: GL_INVALID_VALUE", bad_scale[i]);
		te_error(what, TE_INVALID_VALUE);
	}
	te_state("...and the scales stayed", te_env_float(TE_RGB_SCALE) == 2 && te_env_float(TE_ALPHA_SCALE) == 4);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, 0x8583, (int)TE_TEXTURE);
	te_error("a fourth source (0x8583): GL_INVALID_ENUM", TE_INVALID_ENUM);
	C(glGetTexEnviv, (uint32)TE_TEXTURE_ENV, 0x8593, alloc(16));
	te_error("asking for a fourth operand (0x8593): GL_INVALID_ENUM", TE_INVALID_ENUM);

	// Each unit has its own
	te_active(1);
	te_state("unit 1 still has a new context's values", te_defaults());
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)TE_INTERPOLATE);
	te_active(0);
	te_state("...and what it is given does not reach unit 0", te_env_int(TE_COMBINE_RGB) == TE_ADD_SIGNED);

	// The attribute stack: the texture group holds them
	C(glPushAttrib, (uint32)TE_TEXTURE_BIT);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)TE_REPLACE);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_ALPHA, (int)TE_ADD);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, 4);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, 1);
	for (int k = 0; k < 3; k++) {
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + k), (int)TE_CONSTANT);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + k), (int)TE_CONSTANT);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_RGB + k), (int)TE_ONE_MINUS_SRC_ALPHA);
		C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_OPERAND0_ALPHA + k), (int)TE_ONE_MINUS_SRC_ALPHA);
	}
	te_active(1);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)TE_MODULATE);
	te_active(0);
	C(glPopAttrib);
	// ...another unit's texture as a source among them
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + 2), (int)TE_TEXTURE1);
	C(glPushAttrib, (uint32)TE_TEXTURE_BIT);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + 2), (int)TE_TEXTURE0);
	te_state("GL_SOURCE2_ALPHA GL_TEXTURE0_ARB inside glPushAttrib", te_env_int(TE_SOURCE0_ALPHA + 2) == TE_TEXTURE0);
	C(glPopAttrib);
	te_state("glPopAttrib brings GL_TEXTURE1_ARB back", te_env_int(TE_SOURCE0_ALPHA + 2) == TE_TEXTURE1);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + 2), (int)te_sources[0]);
	ok = te_env_int(TE_COMBINE_RGB) == TE_ADD_SIGNED && te_env_int(TE_COMBINE_ALPHA) == TE_SUBTRACT
		&& te_env_float(TE_RGB_SCALE) == 2 && te_env_float(TE_ALPHA_SCALE) == 4;
	for (int k = 0; k < 3; k++)
		ok = ok && te_env_int(TE_SOURCE0_RGB + k) == TE_PRIMARY_COLOR && te_env_int(TE_SOURCE0_ALPHA + k) == (int)te_sources[0]
			&& te_env_int(TE_OPERAND0_RGB + k) == TE_ONE_MINUS_SRC_ALPHA && te_env_int(TE_OPERAND0_ALPHA + k) == TE_ONE_MINUS_SRC_ALPHA;
	te_state("glPopAttrib brings all sixteen back", ok);
	te_active(1);
	te_state("...and unit 1's", te_env_int(TE_COMBINE_RGB) == TE_INTERPOLATE);
	te_active(0);
	te_error("...without an error", 0);

	// A display list holds the calls, and makes the errors when it is called
	const uint32 list = C(glGenLists, 1);
	C(glNewList, list, (uint32)TE_COMPILE);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_COMBINE_RGB, (int)TE_DOT3_RGB_ARB);
	C(glTexEnvf, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, 4.0f);
	C(glTexEnvfv, (uint32)TE_TEXTURE_ENV, (uint32)TE_ALPHA_SCALE, te_floats({1}));
	const uint32 v = alloc(4);
	WriteMacInt32(v, TE_CONSTANT);
	C(glTexEnviv, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + 1), v);
	WriteMacInt32(v, TE_TEXTURE);			// The list has its own copy
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_ALPHA + 1), (int)TE_TEXTURE1);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)(TE_SOURCE0_RGB + 2), (int)TE_TEXTURE2);
	te_error("a source of a unit there is not, in a list being compiled: no error yet", 0);
	C(glGetError);
	C(glTexEnvi, (uint32)TE_TEXTURE_ENV, (uint32)TE_RGB_SCALE, 3);
	C(glEndList);
	te_state("compiling a list changes nothing", te_env_int(TE_COMBINE_RGB) == TE_ADD_SIGNED && te_env_float(TE_RGB_SCALE) == 2);
	te_error("...and makes no error", 0);
	C(glCallList, list);
	te_state("calling it does", te_env_int(TE_COMBINE_RGB) == TE_DOT3_RGB_ARB && te_env_float(TE_RGB_SCALE) == 4
		&& te_env_float(TE_ALPHA_SCALE) == 1 && te_env_int(TE_SOURCE0_RGB + 1) == TE_CONSTANT
		&& te_env_int(TE_SOURCE0_ALPHA + 1) == TE_TEXTURE1);
	// The first error is the one kept: the source of a unit there is not
	te_error("...and GL_TEXTURE2_ARB in it is GL_INVALID_ENUM then", TE_INVALID_ENUM);
	C(glDeleteLists, list, 1);

	// Back to a new context's values
	const TeUnit fresh[2] = {te_unit(TE_RGBA, 0xffffffff, TE_MODULATE), te_unit(TE_RGBA, 0xffffffff, TE_MODULATE)};
	te_set(fresh);
	te_active(1);
	C(glDisable, (uint32)TE_TEXTURE_2D);
	te_active(0);
	C(glDisable, (uint32)TE_TEXTURE_2D);
	te_error("the state tests left no error", 0);
}

static void te_tests()
{
	te_view();
	te_state_tests();
	te_fixed_pictures();
	te_combine_pictures();
	te_crossbar_pictures();
	// As it was found
	const TeUnit fresh[2] = {te_unit(TE_RGBA, 0xffffffff, TE_MODULATE), te_unit(TE_RGBA, 0xffffffff, TE_MODULATE)};
	te_set(fresh);
	te_view();
	C(glColor4f, 1.0f, 1.0f, 1.0f, 1.0f);
}
