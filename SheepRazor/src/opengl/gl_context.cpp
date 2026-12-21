/*
 *  gl_context.cpp - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  OpenGL 1.1 on the CPU as far as the vertices go: transformation,
 *  texture coordinate generation (glTexGen), fog, clipping against the near and
 *  far planes, w and the user clip planes, culling, and polygon offset happen
 *  here. What is left is triangles in pixels, and those go to the RAVE
 *  engine's GPU drawing (rave_gpu.h) as they are. Raster images (glDrawPixels,
 *  glBitmap) are textures drawn as rectangles there.
 *
  *  Two texture units, as ARB_multitexture names them (GL_TEXTURE0_ARB and
 *  GL_TEXTURE1_ARB; the engine's count is rave_gpu::TextureUnits()). Each
 *  has its own enable, binding, environment, texture matrix, current
 *  coordinates, texture generation and client array. Unit 1 is drawn after
 *  unit 0, as the environments say; see make_state().
 *
 *  Lighting (gl_light.h) is worked out per vertex here, from the eye-space
 *  position and normal, and its colours feed the same path as glColor.
 *
 *  Display lists keep the calls made between glNewList and glEndList. A
 *  call that reads guest memory has its data copied when it is recorded,
 *  and a list runs with those copies in place of the guest's memory.
 *
 *  The stencil buffer is on the GPU with the depth buffer, per context:
 *  see rave_gpu::TargetNew. Raster images (glDrawPixels, glBitmap) are
 *  textures drawn as rectangles there.
 *
 *  Not done yet: colour-index and luminance images and pixel
 *  transfer maps for glDrawPixels (and the other formats and packed types it
 *  does not read), and more. Each is noted once in the log when the guest
 *  asks for it.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../rave/rave_gpu.h"
#include "gl_context.h"
#include "gl_light.h"
#include "gl_pixels.h"
#include "gl_texgen.h"

#include <math.h>
#include <string.h>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace gl {

namespace {

// --- Names and values from the OpenGL headers ---

enum {
	GL_FALSE = 0, GL_TRUE = 1,
	GL_POINTS = 0, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN, GL_QUADS, GL_QUAD_STRIP, GL_POLYGON,
	GL_ADD = 0x0104,
	GL_NEVER = 0x0200, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
	GL_ZERO = 0, GL_ONE = 1, GL_SRC_COLOR = 0x0300, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
	GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
	GL_SRC_ALPHA_SATURATE,
	GL_FRONT_LEFT = 0x0400, GL_FRONT_RIGHT, GL_BACK_LEFT, GL_BACK_RIGHT, GL_FRONT, GL_BACK, GL_LEFT,
	GL_RIGHT, GL_FRONT_AND_BACK,
	GL_NO_ERROR = 0, GL_INVALID_ENUM = 0x0500, GL_INVALID_VALUE, GL_INVALID_OPERATION,
	GL_STACK_OVERFLOW, GL_STACK_UNDERFLOW, GL_OUT_OF_MEMORY,
	GL_CW = 0x0900, GL_CCW,
	GL_CURRENT_COLOR = 0x0B00, GL_CURRENT_TEXTURE_COORDS = 0x0B03, GL_POINT_SIZE = 0x0B11,
	GL_LINE_WIDTH = 0x0B21, GL_POLYGON_MODE = 0x0B40, GL_CULL_FACE = 0x0B44, GL_CULL_FACE_MODE,
	GL_FRONT_FACE, GL_LIGHTING = 0x0B50, GL_SHADE_MODEL = 0x0B54, GL_FOG = 0x0B60,
	GL_FOG_INDEX, GL_FOG_DENSITY, GL_FOG_START, GL_FOG_END, GL_FOG_MODE, GL_FOG_COLOR,
	GL_DEPTH_RANGE = 0x0B70, GL_DEPTH_TEST, GL_DEPTH_WRITEMASK, GL_DEPTH_CLEAR_VALUE, GL_DEPTH_FUNC,
	GL_STENCIL_TEST = 0x0B90, GL_STENCIL_CLEAR_VALUE = 0x0B91, GL_STENCIL_FUNC, GL_STENCIL_VALUE_MASK,
	GL_STENCIL_FAIL, GL_STENCIL_PASS_DEPTH_FAIL, GL_STENCIL_PASS_DEPTH_PASS, GL_STENCIL_REF,
	GL_STENCIL_WRITEMASK,
	GL_MATRIX_MODE = 0x0BA0, GL_VIEWPORT = 0x0BA2,
	GL_MODELVIEW_STACK_DEPTH, GL_PROJECTION_STACK_DEPTH, GL_TEXTURE_STACK_DEPTH,
	GL_MODELVIEW_MATRIX, GL_PROJECTION_MATRIX, GL_TEXTURE_MATRIX,
	GL_ALPHA_TEST = 0x0BC0, GL_ALPHA_TEST_FUNC, GL_ALPHA_TEST_REF,
	GL_BLEND_DST = 0x0BE0, GL_BLEND_SRC, GL_BLEND,
	GL_COLOR_LOGIC_OP = 0x0BF2,
	GL_AUX_BUFFERS = 0x0C00, GL_DRAW_BUFFER, GL_READ_BUFFER,
	GL_SCISSOR_BOX = 0x0C10, GL_SCISSOR_TEST,
	GL_COLOR_CLEAR_VALUE = 0x0C22, GL_COLOR_WRITEMASK,
	GL_RGBA_MODE = 0x0C31, GL_DOUBLEBUFFER, GL_STEREO,
	GL_TEXTURE_GEN_S = 0x0C60, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q,
	GL_S = 0x2000, GL_T, GL_R, GL_Q,
	GL_EYE_LINEAR = 0x2400, GL_OBJECT_LINEAR, GL_SPHERE_MAP,
	GL_TEXTURE_GEN_MODE = 0x2500, GL_OBJECT_PLANE, GL_EYE_PLANE,
	GL_UNPACK_SWAP_BYTES = 0x0CF0, GL_UNPACK_LSB_FIRST, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
	GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT,
	GL_PACK_SWAP_BYTES = 0x0D00, GL_PACK_LSB_FIRST, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
	GL_PACK_SKIP_PIXELS, GL_PACK_ALIGNMENT,
	GL_MAX_LIST_NESTING = 0x0B31,
	GL_MAX_EVAL_ORDER = 0x0D30, GL_MAX_LIGHTS, GL_MAX_CLIP_PLANES, GL_MAX_TEXTURE_SIZE,
	GL_MAX_PIXEL_MAP_TABLE, GL_MAX_ATTRIB_STACK_DEPTH, GL_MAX_MODELVIEW_STACK_DEPTH,
	GL_MAX_NAME_STACK_DEPTH, GL_MAX_PROJECTION_STACK_DEPTH, GL_MAX_TEXTURE_STACK_DEPTH,
	GL_MAX_VIEWPORT_DIMS, GL_MAX_CLIENT_ATTRIB_STACK_DEPTH,
	GL_SUBPIXEL_BITS = 0x0D50, GL_INDEX_BITS, GL_RED_BITS, GL_GREEN_BITS, GL_BLUE_BITS, GL_ALPHA_BITS,
	GL_DEPTH_BITS, GL_STENCIL_BITS, GL_ACCUM_RED_BITS, GL_ACCUM_GREEN_BITS, GL_ACCUM_BLUE_BITS,
	GL_ACCUM_ALPHA_BITS,
	GL_TEXTURE_1D = 0x0DE0, GL_TEXTURE_2D,
	GL_TEXTURE_WIDTH = 0x1000, GL_TEXTURE_HEIGHT, GL_TEXTURE_INTERNAL_FORMAT = 0x1003,
	GL_TEXTURE_BORDER_COLOR, GL_TEXTURE_BORDER,
	GL_BYTE = 0x1400, GL_UNSIGNED_BYTE, GL_SHORT, GL_UNSIGNED_SHORT, GL_INT, GL_UNSIGNED_INT, GL_FLOAT,
	GL_DOUBLE = 0x140A, GL_2_BYTES = 0x1407, GL_3_BYTES, GL_4_BYTES,
	GL_MODELVIEW = 0x1700, GL_PROJECTION, GL_TEXTURE,
	GL_COLOR_INDEX = 0x1900, GL_STENCIL_INDEX, GL_DEPTH_COMPONENT, GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA,
	GL_RGB, GL_RGBA, GL_LUMINANCE, GL_LUMINANCE_ALPHA,
	GL_POINT = 0x1B00, GL_LINE, GL_FILL,
	GL_FLAT = 0x1D00, GL_SMOOTH,
	GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01, GL_INCR, GL_DECR,
	GL_INVERT = 0x150A,
	GL_MODULATE = 0x2100, GL_DECAL,
	GL_TEXTURE_ENV_MODE = 0x2200, GL_TEXTURE_ENV_COLOR, GL_TEXTURE_ENV = 0x2300,
	GL_NEAREST = 0x2600, GL_LINEAR,
	GL_EXP = 0x0800, GL_EXP2,
	GL_NEAREST_MIPMAP_NEAREST = 0x2700, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR,
	GL_LINEAR_MIPMAP_LINEAR,
	GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T,
	GL_CLAMP = 0x2900, GL_REPEAT,
	GL_POLYGON_OFFSET_UNITS = 0x2A00, GL_POLYGON_OFFSET_POINT, GL_POLYGON_OFFSET_LINE,
	GL_R3_G3_B2 = 0x2A10,
	GL_CLIP_PLANE0 = 0x3000, GL_LIGHT0 = 0x4000,
	GL_DEPTH_BUFFER_BIT = 0x0100, GL_ACCUM_BUFFER_BIT = 0x0200, GL_STENCIL_BUFFER_BIT = 0x0400,
	GL_COLOR_BUFFER_BIT = 0x4000,
	GL_POLYGON_OFFSET_FILL = 0x8037, GL_POLYGON_OFFSET_FACTOR,
	GL_ALPHA4 = 0x803B, GL_ALPHA8, GL_ALPHA12, GL_ALPHA16,
	GL_LUMINANCE4, GL_LUMINANCE8, GL_LUMINANCE12, GL_LUMINANCE16,
	GL_LUMINANCE4_ALPHA4, GL_LUMINANCE6_ALPHA2, GL_LUMINANCE8_ALPHA8, GL_LUMINANCE12_ALPHA4,
	GL_LUMINANCE12_ALPHA12, GL_LUMINANCE16_ALPHA16,
	GL_INTENSITY, GL_INTENSITY4, GL_INTENSITY8, GL_INTENSITY12, GL_INTENSITY16,
	GL_RGB4 = 0x804F, GL_RGB5, GL_RGB8, GL_RGB10, GL_RGB12, GL_RGB16,
	GL_RGBA2, GL_RGBA4, GL_RGB5_A1, GL_RGBA8, GL_RGB10_A2, GL_RGBA12, GL_RGBA16,
	GL_TEXTURE_PRIORITY = 0x8066, GL_TEXTURE_RESIDENT, GL_TEXTURE_BINDING_1D, GL_TEXTURE_BINDING_2D,
	GL_PROXY_TEXTURE_1D = 0x8063, GL_PROXY_TEXTURE_2D,
	GL_VERTEX_ARRAY = 0x8074, GL_NORMAL_ARRAY, GL_COLOR_ARRAY, GL_INDEX_ARRAY, GL_TEXTURE_COORD_ARRAY,
	GL_EDGE_FLAG_ARRAY,
	GL_VERTEX_ARRAY_POINTER = 0x808E, GL_NORMAL_ARRAY_POINTER, GL_COLOR_ARRAY_POINTER,
	GL_INDEX_ARRAY_POINTER, GL_TEXTURE_COORD_ARRAY_POINTER, GL_EDGE_FLAG_ARRAY_POINTER,
	GL_BGR_EXT = 0x80E0, GL_BGRA_EXT,
	GL_CLAMP_TO_EDGE = 0x812F,
	GL_TEXTURE0_ARB = 0x84C0,
	GL_ACTIVE_TEXTURE_ARB = 0x84E0, GL_CLIENT_ACTIVE_TEXTURE_ARB = 0x84E1,
	GL_MAX_TEXTURE_UNITS_ARB = 0x84E2,
	GL_COMPILE = 0x1300, GL_COMPILE_AND_EXECUTE,
	GL_LIGHT_MODEL_LOCAL_VIEWER = 0x0B51, GL_LIGHT_MODEL_TWO_SIDE, GL_LIGHT_MODEL_AMBIENT,
	GL_COLOR_MATERIAL_FACE = 0x0B55, GL_COLOR_MATERIAL_PARAMETER, GL_COLOR_MATERIAL,
	GL_NORMALIZE = 0x0BA1,
	GL_AMBIENT = 0x1200, GL_DIFFUSE, GL_SPECULAR, GL_POSITION, GL_SPOT_DIRECTION, GL_SPOT_EXPONENT,
	GL_SPOT_CUTOFF, GL_CONSTANT_ATTENUATION, GL_LINEAR_ATTENUATION, GL_QUADRATIC_ATTENUATION,
	GL_EMISSION = 0x1600, GL_SHININESS, GL_AMBIENT_AND_DIFFUSE, GL_COLOR_INDEXES
};

const int MAX_TEXTURE_SIZE = 1024;
const int MAX_LEVELS = 11;					// Down from MAX_TEXTURE_SIZE
const size_t STACK_DEPTH[3] = {32, 2, 2};	// Modelview, projection, texture
const int MAX_UNITS = 2;					// Texture units the state has
const size_t ATTRIB_DEPTH = 16;

// Names of the calls, for the variants of glVertex, glColor and so on
const char *const names[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "gl_functions.inc"
#undef GL_FUNCTION
};

// How many arguments each call takes
const int nargs[] = {
#define GL_FUNCTION(n, name, ret, args) (int)(sizeof(args) - 1),
#include "gl_functions.inc"
#undef GL_FUNCTION
};


// --- Guest memory ---

// The copies a display list keeps of the guest memory its calls read. While
// the list runs, the addresses from BLOB_BASE up to BLOB_BASE + blob_size
// are its copies: blob_data holds them. Outside a list blob_data is NULL,
// and no address is one of them.
const uint32 BLOB_BASE = 0xf0000000;
uint8 *blob_data = NULL;
uint32 blob_size = 0;

inline bool in_blob(uint32 addr, uint32 size)
{
	return blob_data && addr >= BLOB_BASE && addr - BLOB_BASE < blob_size && size <= blob_size - (addr - BLOB_BASE);
}

// Whether the guest's range is in its RAM
inline bool in_ram(uint32 addr, uint32 size)
{
	return addr >= RAMBase && addr - RAMBase < RAMSize && size <= RAMSize - (addr - RAMBase);
}

// Whether the guest's pointer is to its RAM, or to a copy in a running list
bool readable(uint32 addr, uint32 size)
{
	if (in_ram(addr, size) || in_blob(addr, size))
		return true;
	Missing("pointers outside RAM");
	return false;
}

// The host address of guest memory the caller has checked with readable()
uint8 *host_addr(uint32 addr)
{
	if (in_blob(addr, 0))
		return blob_data + (addr - BLOB_BASE);
	return Mac2HostAddr(addr);
}

inline uint32 be16(const uint8 *p) { return (uint32)p[0] << 8 | p[1]; }
inline uint32 be32(const uint8 *p) { return (uint32)p[0] << 24 | (uint32)p[1] << 16 | (uint32)p[2] << 8 | p[3]; }

inline float bef(const uint8 *p)
{
	const uint32 u = be32(p);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

inline double bed(const uint8 *p)
{
	const uint64 u = (uint64)be32(p) << 32 | be32(p + 4);
	double d;
	memcpy(&d, &u, 8);
	return d;
}

int type_size(uint32 type)
{
	switch (type) {
	case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
	case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
	case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
	case GL_DOUBLE: return 8;
	}
	return 0;
}

// One value of a type, as OpenGL turns it into a float: integers as they
// are, or for colours scaled so that the type's range is -1 or 0 to 1
float read_value(const uint8 *p, uint32 type, bool normalize)
{
	switch (type) {
	case GL_BYTE: { const int v = (int8)p[0]; return normalize ? (2 * v + 1) / 255.0f : v; }
	case GL_UNSIGNED_BYTE: return normalize ? p[0] / 255.0f : p[0];
	case GL_SHORT: { const int v = (int16)be16(p); return normalize ? (2 * v + 1) / 65535.0f : v; }
	case GL_UNSIGNED_SHORT: return normalize ? be16(p) / 65535.0f : be16(p);
	case GL_INT: { const int32 v = (int32)be32(p); return normalize ? (float)((2.0 * v + 1) / 4294967295.0) : v; }
	case GL_UNSIGNED_INT: return normalize ? (float)(be32(p) / 4294967295.0) : be32(p);
	case GL_FLOAT: return bef(p);
	case GL_DOUBLE: return (float)bed(p);
	}
	return 0;
}

float clamp01(float x)
{
	return x < 0 ? 0 : x > 1 ? 1 : x;
}


// --- Matrices, column by column as OpenGL keeps them ---

struct Matrix {
	float m[16];
};

const Matrix IDENTITY = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};

Matrix mul(const Matrix &a, const Matrix &b)
{
	Matrix r;
	for (int c = 0; c < 4; c++)
		for (int i = 0; i < 4; i++)
			r.m[c * 4 + i] = a.m[i] * b.m[c * 4] + a.m[4 + i] * b.m[c * 4 + 1]
				+ a.m[8 + i] * b.m[c * 4 + 2] + a.m[12 + i] * b.m[c * 4 + 3];
	return r;
}

void transform(const Matrix &a, const float *v, float *r)
{
	for (int i = 0; i < 4; i++)
		r[i] = a.m[i] * v[0] + a.m[4 + i] * v[1] + a.m[8 + i] * v[2] + a.m[12 + i] * v[3];
}

bool is_identity(const Matrix &a)
{
	return memcmp(&a, &IDENTITY, sizeof(a)) == 0;
}

// The determinant of the 3 by 3 minor of a (column-major) matrix that is
// left when row 'row' and column 'col' are removed
double minor3(const float *m, int row, int col)
{
	double s[3][3];
	for (int r = 0, rr = 0; r < 4; r++) {
		if (r == row)
			continue;
		for (int c = 0, cc = 0; c < 4; c++) {
			if (c != col)
				s[rr][cc++] = m[c * 4 + r];
		}
		rr++;
	}
	return s[0][0] * (s[1][1] * s[2][2] - s[1][2] * s[2][1])
		- s[0][1] * (s[1][0] * s[2][2] - s[1][2] * s[2][0])
		+ s[0][2] * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
}

// The inverse of a, by cofactors. False if a is singular.
bool invert(const Matrix &a, Matrix &r)
{
	double det = 0;
	for (int c = 0; c < 4; c++)
		det += a.m[c * 4] * ((c & 1) ? -1 : 1) * minor3(a.m, 0, c);
	if (det == 0 || !std::isfinite(det))
		return false;
	for (int row = 0; row < 4; row++)
		for (int col = 0; col < 4; col++) {
			// Inverse[row][col] is the cofactor of [col][row] over the determinant
			const double cof = (((row + col) & 1) ? -1 : 1) * minor3(a.m, col, row);
			r.m[col * 4 + row] = (float)(cof / det);
		}
	return true;
}


// --- Objects ---

struct Texture {
	void *gpu = NULL;
	int w = 0, h = 0, levels = 0;		// Of the GPU texture: level 0 and how many
	uint32 defined = 0;					// The levels given, a bit each
	uint32 base = GL_RGBA;				// Base format of the internal format of level 0
	uint32 internal = GL_RGBA;			// As the guest gave it
	uint32 min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
	uint32 wrap_s = GL_REPEAT, wrap_t = GL_REPEAT;
	float priority = 1;
};

}	// namespace

namespace {

// A vertex after transformation
struct Vtx {
	float c[4];		// Clip coordinates
	float col[4];
	float bcol[4];	// The back colour, for two-sided lighting; else col
	float stq[3];	// Texture coordinates s, t and q of unit 0, after its texture matrix
	float st1[3];	// The same for unit 1
	float ez;		// Eye coordinate z, for fog; linear in clip coordinates, so clipping keeps it
};

// A vertex in window coordinates (y up, as OpenGL's). The GPU takes q into
// its 1/w: see projective().
struct WinV {
	float x, y, z, inv_w, s, t, q;
	float rq;		// 1/q where projective() put q into 1/w, else 0
	float s1, t1, q1;	// Unit 1's, which projective() leaves alone
	float fog;		// The fog factor at this vertex, 1 where there is no fog
	const float *col, *bcol;
};

struct ArrayPtr {
	bool on = false;
	int size = 4;
	uint32 type = GL_FLOAT;
	int stride = 0;
	uint32 ptr = 0;
	uint32 step() const { return stride ? stride : size * type_size(type); }
};

// glTexGen's state for one of s, t, r and q. The planes start as the
// identity's rows for that coordinate.
struct TexGen {
	bool on = false;
	uint32 mode = GL_EYE_LINEAR;
	float object_plane[4] = {0, 0, 0, 0};
	float eye_plane[4] = {0, 0, 0, 0};
	explicit TexGen(int i)
	{
		object_plane[i] = eye_plane[i] = 1;
	}
	TexGen() {}
};

// The state glPushAttrib saves, all of it whatever the mask says
// What a texture unit keeps: its enable, binding, environment and current
// coordinates
struct TexUnit {
	bool texture_2d = false;
	uint32 bound_2d = 0;
	uint32 env_mode = GL_MODULATE;
	float env_color[4] = {0, 0, 0, 0};
	float texcoord[4] = {0, 0, 0, 1};
	TexGen texgen[4] = {TexGen(0), TexGen(1), TexGen(2), TexGen(3)};	// s, t, r, q
};

struct Attribs {
	std::set<uint32> enabled;			// For glIsEnabled; the flags below are the ones we use
	bool depth_test = false, blend = false, alpha_test = false, cull = false;
	bool scissor_test = false, offset_fill = false, offset_line = false, offset_point = false;
	uint32 depth_func = GL_LESS;
	bool depth_mask = true;
	uint32 blend_src = GL_ONE, blend_dst = GL_ZERO;
	uint32 alpha_func = GL_ALWAYS;
	float alpha_ref = 0;
	uint32 cull_mode = GL_BACK, front_face = GL_CCW;
	uint32 shade_model = GL_SMOOTH;
	uint32 polygon_mode[2] = {GL_FILL, GL_FILL};	// Front, back
	float offset_factor = 0, offset_units = 0;
	float line_width = 1, point_size = 1;
	bool color_mask[4] = {true, true, true, true};
	float clear_color[4] = {0, 0, 0, 0};
	double clear_depth = 1;
	bool stencil_test = false;
	uint32 stencil_func = GL_ALWAYS;
	int32 stencil_ref = 0;				// Clamped to 0 to 255
	uint32 stencil_value_mask = 0xffffffff;
	uint32 stencil_fail = GL_KEEP, stencil_zfail = GL_KEEP, stencil_zpass = GL_KEEP;
	uint32 stencil_writemask = 0xffffffff;
	int32 clear_stencil = 0;
	uint32 draw_buffer = GL_BACK, read_buffer = GL_BACK;
	TexUnit tu[MAX_UNITS];
	int32 viewport[4] = {0, 0, 0, 0};
	double depth_near = 0, depth_far = 1;
	int32 scissor_box[4] = {0, 0, 0, 0};
	float color[4] = {1, 1, 1, 1};
	float normal[3] = {0, 0, 1};
	bool normalize = false;				// GL_NORMALIZE
	light::State lit;					// Lighting and colour material
	bool raster_valid = true;			// glRasterPos was inside the clip volume
	float raster_pos[3] = {0, 0, 0};	// Window coordinates, y up, as glRasterPos left them
	float raster_color[4] = {1, 1, 1, 1};
	float zoom[2] = {1, 1};				// glPixelZoom
	bool fog = false;
	uint32 fog_mode = GL_EXP;
	float fog_density = 1, fog_start = 0, fog_end = 1;
	float fog_color[4] = {0, 0, 0, 0};
	float clip_plane[6][4] = {};	// User clip planes in eye coordinates, as glClipPlane left them
	bool clip_on[6] = {};
};

struct ClientAttribs {
	ArrayPtr vertex, color, normal;
	ArrayPtr texcoord[MAX_UNITS];
	int client_unit = 0;				// glClientActiveTextureARB
	int32 unpack_alignment = 4, unpack_row_length = 0, unpack_skip_rows = 0, unpack_skip_pixels = 0;
	int32 pack_alignment = 4, pack_row_length = 0, pack_skip_rows = 0, pack_skip_pixels = 0;
	bool unpack_swap = false, pack_swap = false;
	bool unpack_lsb = false, pack_lsb = false;           // unpack_lsb: the bit order of glBitmap
};

// How the texture environment colours a vertex
struct Env {
	bool textured;
	bool kd_color;			// Scale the texture by the vertex colour, or by one
	bool ks_color;			// Add the vertex colour
	bool alpha_one;			// The vertex's alpha is one
	bool fog;				// Fog is on: the colours are blended with fog_rgb by each vertex's fog factor
	float fog_rgb[3];
	// The enabled user clip planes, in clip coordinates (see user_planes)
	int nuser = 0;
	float user[6][4];
};

// What the variants of glVertex, glColor and the rest are
enum { IM_NONE, IM_VERTEX, IM_COLOR, IM_TEXCOORD, IM_NORMAL, IM_MULTITEXCOORD, IM_RASTERPOS, IM_INDEX };
struct Immediate {
	uint8 what = IM_NONE;
	uint8 count = 0;
	uint32 type = 0;
	bool vector = false;
};
Immediate immediate[F_COUNT];

// A display list: its calls, the arguments of each, the client state that
// the array calls take, and the copies of the guest memory they read
struct Command {
	int f;
	uint32 first;		// Its arguments start here in DisplayList::args
	int snap;			// -1, or the index of its client state in DisplayList::snaps
};
struct DisplayList {
	std::vector<Command> cmds;
	std::vector<Arg> args;
	std::vector<ClientAttribs> snaps;
	std::vector<uint8> blob;
};

}	// namespace

// What an application's contexts share: textures, and the names of
// textures and display lists
struct Shared {
	std::map<uint32, Texture> textures;	// Name 0 is the default texture
	uint32 next_texture = 1, next_list = 1;
	std::map<uint32, std::shared_ptr<DisplayList> > lists;	// Made by glNewList
	std::set<uint32> reserved_lists;						// Named by glGenLists, not yet made
	std::set<Context *> contexts;
};

struct Context {
	Shared *shared;
	Format format;
	void *target = NULL;
	int w = 0, h = 0;
	bool sized = false;
	bool stencil_ok = false;			// The target has stencil bits (see ContextSetSize)
	uint32 error = GL_NO_ERROR;

	// Modelview, projection, then each unit's texture; back() is current.
	// matrix_mode 2 is the active unit's texture stack (stack_index()).
	std::vector<Matrix> stacks[2 + MAX_UNITS];
	int matrix_mode = 0;
	Matrix mvp;
	bool mvp_valid = false;
	uint32 mvp_serial = 1;				// Changes with mvp
	bool texture_identity[MAX_UNITS] = {true, true};
	int active_unit = 0;				// glActiveTextureARB; not part of the attribute stacks

	Attribs a;
	ClientAttribs ca;
	std::vector<Attribs> attrib_stack;
	std::vector<ClientAttribs> client_attrib_stack;

	// glLockArraysEXT: positions transformed once
	int lock_first = 0, lock_count = 0;
	std::vector<Vtx> lock_cache;
	std::vector<uint32> lock_serial;	// mvp_serial of each entry, 0 for none

	bool in_begin = false;
	uint32 prim_mode = 0;
	std::vector<Vtx> prim;

	uint32 list_mode = 0;				// GL_COMPILE or GL_COMPILE_AND_EXECUTE while a list is made, else 0
	std::shared_ptr<DisplayList> compiling;
	uint32 list_base = 0;
	int list_depth = 0;					// Lists running inside each other

	// Scratch
	std::vector<rave_gpu::Vertex> out;
	std::vector<Vtx> clip_a, clip_b;
	std::vector<WinV> win;
	std::vector<Vtx> verts;
	std::vector<uint32> indices;
	std::vector<int> slots;
	std::vector<uint32> pixels;
};

namespace {

void set_error(Context *c, uint32 e)
{
	if (c->error == GL_NO_ERROR)
		c->error = e;
}

// The stack a matrix mode means now
int stack_index(const Context *c, int mode)
{
	return mode == 2 ? 2 + c->active_unit : mode;
}

Matrix &current_matrix(Context *c)
{
	return c->stacks[stack_index(c, c->matrix_mode)].back();
}

void matrix_changed(Context *c)
{
	if (c->matrix_mode == 2)
		c->texture_identity[c->active_unit] = is_identity(c->stacks[stack_index(c, 2)].back());
	else {
		c->mvp_valid = false;
		c->mvp_serial++;
		if (c->mvp_serial == 0)
			c->mvp_serial = 1;
	}
}

const Matrix &get_mvp(Context *c)
{
	if (!c->mvp_valid) {
		c->mvp = mul(c->stacks[1].back(), c->stacks[0].back());
		c->mvp_valid = true;
	}
	return c->mvp;
}

void mult_matrix(Context *c, const Matrix &m)
{
	Matrix &cur = current_matrix(c);
	cur = mul(cur, m);
	matrix_changed(c);
}

bool read_matrix(uint32 addr, bool dbl, Matrix &m)
{
	if (!readable(addr, dbl ? 128 : 64))
		return false;
	const uint8 *p = host_addr(addr);
	for (int i = 0; i < 16; i++)
		m.m[i] = dbl ? (float)bed(p + 8 * i) : bef(p + 4 * i);
	for (int i = 0; i < 16; i += 4)
		Note("column %d: %g %g %g %g", i / 4, m.m[i], m.m[i + 1], m.m[i + 2], m.m[i + 3]);
	return true;
}


// --- Textures ---

Texture *find_texture(Context *c, uint32 name)
{
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	return i == c->shared->textures.end() ? NULL : &i->second;
}

Texture &bound_texture(Context *c)
{
	return c->shared->textures[c->a.tu[c->active_unit].bound_2d];
}

// The base format of an internal format, or 0 for one that is not
uint32 base_format(uint32 internal)
{
	switch (internal) {
	case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
		return GL_LUMINANCE;
	case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2:
	case GL_LUMINANCE8_ALPHA8: case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16:
		return GL_LUMINANCE_ALPHA;
	case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10:
	case GL_RGB12: case GL_RGB16:
		return GL_RGB;
	case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case GL_RGB10_A2:
	case GL_RGBA12: case GL_RGBA16:
		return GL_RGBA;
	case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
		return GL_ALPHA;
	case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
		return GL_INTENSITY;
	}
	return 0;
}

bool has_alpha(uint32 base)
{
	return base == GL_RGBA || base == GL_LUMINANCE_ALPHA || base == GL_ALPHA || base == GL_INTENSITY;
}

int format_components(uint32 format)
{
	switch (format) {
	case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
	case GL_LUMINANCE_ALPHA: return 2;
	case GL_RGB: case GL_BGR_EXT: return 3;
	case GL_RGBA: case GL_BGRA_EXT: return 4;
	}
	return 0;
}

// The guest's image as 0xAARRGGBB in the texture's base format. False if
// we cannot read it.
bool unpack_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, uint32 base, std::vector<uint32> &out)
{
	const int n = format_components(format);
	const int size = type_size(type);
	if (n == 0 || size == 0 || type == GL_DOUBLE) {
		Missing("a texture image format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return false;
	}
	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const int group = n * size;
	const int align = c->ca.unpack_alignment;
	uint32 row_bytes = row_length * group;
	if (size < align)
		row_bytes = (row_bytes + align - 1) / align * align;
	const uint32 start = addr + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * group;
	if (!readable(start, (h - 1) * row_bytes + w * group))
		return false;
	if (c->ca.unpack_swap && size > 1)
		Missing("GL_UNPACK_SWAP_BYTES");

	out.resize(w * h);
	const uint8 *src = host_addr(start);
	for (int y = 0; y < h; y++) {
		const uint8 *p = src + y * row_bytes;
		for (int x = 0; x < w; x++, p += group) {
			float v[4];
			for (int i = 0; i < n; i++)
				v[i] = clamp01(read_value(p + i * size, type, true));
			float r = 0, g = 0, b = 0, a = 1;
			switch (format) {
			case GL_RED: r = v[0]; break;
			case GL_GREEN: g = v[0]; break;
			case GL_BLUE: b = v[0]; break;
			case GL_ALPHA: a = v[0]; break;
			case GL_LUMINANCE: r = g = b = v[0]; break;
			case GL_LUMINANCE_ALPHA: r = g = b = v[0]; a = v[1]; break;
			case GL_RGB: r = v[0]; g = v[1]; b = v[2]; break;
			case GL_BGR_EXT: b = v[0]; g = v[1]; r = v[2]; break;
			case GL_RGBA: r = v[0]; g = v[1]; b = v[2]; a = v[3]; break;
			case GL_BGRA_EXT: b = v[0]; g = v[1]; r = v[2]; a = v[3]; break;
			}
			// What the internal format keeps of it
			switch (base) {
			case GL_RGB: a = 1; break;
			case GL_LUMINANCE: g = b = r; a = 1; break;
			case GL_LUMINANCE_ALPHA: g = b = r; break;
			case GL_ALPHA: r = g = b = 1; break;
			case GL_INTENSITY: g = b = a = r; break;
			}
			out[y * w + x] = (uint32)(a * 255 + 0.5f) << 24 | (uint32)(r * 255 + 0.5f) << 16
				| (uint32)(g * 255 + 0.5f) << 8 | (uint32)(b * 255 + 0.5f);
		}
	}
	return true;
}

int level_count(int w, int h)
{
	int n = 1;
	while ((w > 1 || h > 1) && n < MAX_LEVELS + 1) {
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		n++;
	}
	return n;
}

void tex_image(Context *c, const Arg *a)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const uint32 internal = a[2].u;
	const int w = (int32)a[3].u, h = (int32)a[4].u, border = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	const uint32 base = base_format(internal);
	if (target == GL_PROXY_TEXTURE_2D)
		return;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (base == 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (level < 0 || level >= MAX_LEVELS || w < 0 || h < 0 || w > MAX_TEXTURE_SIZE || h > MAX_TEXTURE_SIZE) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (border != 0)
		Missing("texture borders");
	if (w == 0 || h == 0)
		return;

	Texture &t = bound_texture(c);
	const int w0 = w << level, h0 = h << level;
	if (level == 0 || !t.gpu) {
		if (!t.gpu || t.w != w0 || t.h != h0) {
			if (t.gpu)
				rave_gpu::TextureDelete(t.gpu);
			t.w = w0;
			t.h = h0;
			t.levels = level_count(w0, h0);
			t.gpu = rave_gpu::TextureNewLevels(w0, h0, t.levels);
			t.defined = 0;
		}
		if (level == 0) {
			t.base = base;
			t.internal = internal;
		}
	} else if (level >= t.levels || (t.w >> level ? t.w >> level : 1) != w || (t.h >> level ? t.h >> level : 1) != h) {
		Note("level %d is %dx%d, not of a %dx%d texture", level, w, h, t.w, t.h);
		return;
	}
	if (!t.gpu)
		return;
	t.defined |= 1u << level;

	std::vector<uint32> &image = c->pixels;
	if (pixels == 0 || !unpack_image(c, pixels, w, h, format, type, t.base, image))
		image.assign(w * h, 0);
	rave_gpu::TextureUpdateRect(t.gpu, level, 0, 0, w, h, &image[0]);
}

void tex_sub_image(Context *c, const Arg *a)
{
	const uint32 target = a[0].u;
	const int level = (int32)a[1].u;
	const int x = (int32)a[2].u, y = (int32)a[3].u, w = (int32)a[4].u, h = (int32)a[5].u;
	const uint32 format = a[6].u, type = a[7].u, pixels = a[8].u;
	if (target != GL_TEXTURE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	if (!t.gpu || level < 0 || level >= t.levels || !(t.defined & (1u << level))) {
		set_error(c, GL_INVALID_OPERATION);
		return;
	}
	const int lw = t.w >> level ? t.w >> level : 1, lh = t.h >> level ? t.h >> level : 1;
	if (x < 0 || y < 0 || w < 0 || h < 0 || x + w > lw || y + h > lh) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (w == 0 || h == 0 || pixels == 0)
		return;
	if (unpack_image(c, pixels, w, h, format, type, t.base, c->pixels))
		rave_gpu::TextureUpdateRect(t.gpu, level, x, y, w, h, &c->pixels[0]);
}

void tex_parameter(Context *c, uint32 target, uint32 pname, float value)
{
	if (target != GL_TEXTURE_2D) {
		if (target != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return;
	}
	Texture &t = bound_texture(c);
	const uint32 v = (uint32)value;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER: t.min_filter = v; break;
	case GL_TEXTURE_MAG_FILTER: t.mag_filter = v; break;
	case GL_TEXTURE_WRAP_S: t.wrap_s = v; break;
	case GL_TEXTURE_WRAP_T: t.wrap_t = v; break;
	case GL_TEXTURE_PRIORITY: t.priority = value; break;
	case GL_TEXTURE_BORDER_COLOR: break;
	default: set_error(c, GL_INVALID_ENUM); break;
	}
}

void delete_texture(Context *c, uint32 name)
{
	if (name == 0)
		return;
	std::map<uint32, Texture>::iterator i = c->shared->textures.find(name);
	if (i == c->shared->textures.end())
		return;
	if (i->second.gpu)
		rave_gpu::TextureDelete(i->second.gpu);
	c->shared->textures.erase(i);
	for (std::set<Context *>::iterator k = c->shared->contexts.begin(); k != c->shared->contexts.end(); ++k)
		for (int u = 0; u < MAX_UNITS; u++)
			if ((*k)->a.tu[u].bound_2d == name)
				(*k)->a.tu[u].bound_2d = 0;
}


// --- Drawing state ---

uint32 blend_factor(uint32 f)
{
	switch (f) {
	case GL_ZERO: return rave_gpu::BF_ZERO;
	case GL_ONE: return rave_gpu::BF_ONE;
	case GL_SRC_COLOR: return rave_gpu::BF_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return rave_gpu::BF_ONE_MINUS_SRC_COLOR;
	case GL_SRC_ALPHA: return rave_gpu::BF_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return rave_gpu::BF_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return rave_gpu::BF_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return rave_gpu::BF_ONE_MINUS_DST_ALPHA;
	case GL_DST_COLOR: return rave_gpu::BF_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return rave_gpu::BF_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA_SATURATE: return rave_gpu::BF_SRC_ALPHA_SATURATE;
	}
	return rave_gpu::BF_ONE;
}

// OpenGL's comparison functions in the engine's numbering
uint32 compare_func(uint32 f)
{
	if (f == GL_NEVER)
		return 8;
	if (f > GL_NEVER && f <= GL_ALWAYS)
		return f - GL_NEVER;
	return 7;
}

// glStencilOp's operations in the engine's numbering, or -1 for one that
// OpenGL 1.1 does not have
int stencil_op(uint32 o)
{
	switch (o) {
	case GL_KEEP: return rave_gpu::SO_KEEP;
	case GL_ZERO: return rave_gpu::SO_ZERO;
	case GL_REPLACE: return rave_gpu::SO_REPLACE;
	case GL_INCR: return rave_gpu::SO_INCR;
	case GL_DECR: return rave_gpu::SO_DECR;
	case GL_INVERT: return rave_gpu::SO_INVERT;
	}
	return -1;
}

// The rectangle drawing is confined to, in the target's pixels (y down)
void set_scissor(Context *c, rave_gpu::State &s, bool viewport)
{
	int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h;		// OpenGL's way up
	if (viewport) {
		x0 = c->a.viewport[0]; y0 = c->a.viewport[1];
		x1 = x0 + c->a.viewport[2]; y1 = y0 + c->a.viewport[3];
	}
	if (c->a.scissor_test) {
		const int *b = c->a.scissor_box;
		if (b[0] > x0) x0 = b[0];
		if (b[1] > y0) y0 = b[1];
		if (b[0] + b[2] < x1) x1 = b[0] + b[2];
		if (b[1] + b[3] < y1) y1 = b[1] + b[3];
	}
	if (x1 < x0) x1 = x0;
	if (y1 < y0) y1 = y0;
	s.scissor = true;
	s.sx = x0;
	s.sy = c->h - y1;
	s.sw = x1 - x0;
	s.sh = y1 - y0;
}

// The texture a unit samples: its texture if the unit is enabled and the
// texture has a level to draw (an incomplete one draws nothing, as before)
const Texture *unit_texture(Context *c, int u)
{
	const TexUnit &t = c->a.tu[u];
	if (!t.texture_2d)
		return NULL;
	const Texture *x = find_texture(c, t.bound_2d);
	return x && x->gpu && (x->defined & 1) ? x : NULL;
}

// How a texture is sampled, in the engine's terms
void sampling(const Texture *t, uint8 &sample, bool &filter, uint8 &max_level)
{
	const bool mip = t->min_filter != GL_NEAREST && t->min_filter != GL_LINEAR;
	int levels = 0;
	if (mip)
		while (levels + 1 < t->levels && (t->defined & (2u << levels)))
			levels++;
	filter = t->mag_filter == GL_LINEAR;
	sample = rave_gpu::SAMPLE_GIVEN;
	if (t->min_filter == GL_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= rave_gpu::SAMPLE_MIN_LINEAR;
	if (t->min_filter == GL_NEAREST_MIPMAP_NEAREST || t->min_filter == GL_LINEAR_MIPMAP_NEAREST)
		sample |= rave_gpu::SAMPLE_MIP_NEAREST;
	if (t->min_filter == GL_NEAREST_MIPMAP_LINEAR || t->min_filter == GL_LINEAR_MIPMAP_LINEAR)
		sample |= rave_gpu::SAMPLE_MIP_LINEAR;
	if (t->wrap_s != GL_REPEAT)
		sample |= rave_gpu::SAMPLE_CLAMP_S;
	if (t->wrap_t != GL_REPEAT)
		sample |= rave_gpu::SAMPLE_CLAMP_T;
	max_level = (uint8)levels;
}

// The units the engine draws: the second only where its shaders sample it
int units_available()
{
	const int n = rave_gpu::TextureUnits();
	return n < MAX_UNITS ? n : MAX_UNITS;
}

// The state to draw with now. False if nothing would be drawn.
bool make_state(Context *c, rave_gpu::State &s, Env &env)
{
	const Attribs &a = c->a;
	if (a.alpha_test && a.alpha_func == GL_NEVER)
		return false;
	s.z_func = a.depth_test && c->format.depth ? compare_func(a.depth_func) : 0;
	s.z_write = a.depth_mask;
	s.stencil_test = a.stencil_test && c->stencil_ok;
	if (s.stencil_test) {
		s.stencil_func = (uint8)compare_func(a.stencil_func);
		s.stencil_mask = (uint8)a.stencil_value_mask;
		s.stencil_ref = (uint8)a.stencil_ref;	// Not masked: REPLACE stores it whole, and the compare masks it
		s.stencil_write = (uint8)a.stencil_writemask;
		s.stencil_fail = (uint8)stencil_op(a.stencil_fail);
		s.stencil_zfail = (uint8)stencil_op(a.stencil_zfail);
		s.stencil_zpass = (uint8)stencil_op(a.stencil_zpass);
	}
	if (a.blend) {
		s.src_factor = blend_factor(a.blend_src);
		s.dst_factor = blend_factor(a.blend_dst);
	} else {
		s.src_factor = rave_gpu::BF_ONE;
		s.dst_factor = rave_gpu::BF_ZERO;
	}
	s.color_mask_off = (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8);
	if (a.alpha_test && a.alpha_func != GL_ALWAYS) {
		s.alpha_func = compare_func(a.alpha_func);
		s.alpha_ref = clamp01(a.alpha_ref);
	}
	set_scissor(c, s, true);

	env.textured = env.kd_color = env.ks_color = env.alpha_one = false;
	env.fog = a.fog;
	for (int i = 0; i < 3; i++)
		env.fog_rgb[i] = clamp01(a.fog_color[i]);

	// Unit 1 is applied to what unit 0 made (or to the colour, if unit 0
	// draws nothing), in the shader: see rave.frag.hlsl
	if (a.tu[1].texture_2d && units_available() < 2)
		Missing("texture unit 1 (this build's Direct3D shaders have one sampler)");
	else if (const Texture *t1 = unit_texture(c, 1)) {
		s.texture1 = t1->gpu;
		sampling(t1, s.sample1, s.filter1, s.max_level1);
		switch (a.tu[1].env_mode) {
		case GL_REPLACE: s.env1 = 2; break;
		case GL_DECAL: s.env1 = 4; break;
		case GL_ADD: s.env1 = 3; break;
		case GL_BLEND:
			Missing("GL_BLEND texture environment on unit 1 (drawn as GL_MODULATE)");
			// Fall through
		default:
			s.env1 = 1;
			break;
		}
	}

	const Texture *t = unit_texture(c, 0);
	if (!t)
		return true;
	s.texture = t->gpu;
	sampling(t, s.sample, s.filter, s.max_level);

	env.textured = true;
	switch (a.tu[0].env_mode) {
	case GL_REPLACE:
		s.tex_op = t->base == GL_ALPHA ? 1 : 0;
		env.kd_color = t->base == GL_ALPHA;
		env.alpha_one = has_alpha(t->base);
		break;
	case GL_DECAL:
		s.tex_op = 4;
		break;
	case GL_ADD:
		s.tex_op = 3;
		env.ks_color = true;
		break;
	case GL_BLEND:
		Missing("GL_BLEND texture environment (drawn as GL_MODULATE)");
		// Fall through
	default:
		s.tex_op = 1;
		env.kd_color = true;
		break;
	}
	// Fog after texturing: the colour is scaled (bit 1) and highlighted (bit 2) by
	// what emit() gives, which holds the fog factor and the fog colour
	if (a.fog)
		s.tex_op |= 3;
	return true;
}


// --- Vertices ---


// Whether any of s, t, r and q is generated
bool texgen_on(const Context *c, int u)
{
	for (int i = 0; i < 4; i++)
		if (c->a.tu[u].texgen[i].on)
			return true;
	return false;
}

// Replaces the generated coordinates in tex (s, t, r, q) with the values
// glTexGen gives them, from the object coordinates pos and the object
// normal nrm. OpenGL 1.1, section 2.10. Sphere mapping gives s and t; a
// coordinate it is set for keeps its current value in r and q, which the
// spec does not define for it.
void gen_texcoords(Context *c, int u, const float *pos, const float *nrm, float *tex)
{
	const Attribs &a = c->a;
	const Matrix &mv = c->stacks[0].back();
	float eye[4];
	transform(mv, pos, eye);

	bool sphere = false;
	for (int i = 0; i < 2; i++)
		if (a.tu[u].texgen[i].on && a.tu[u].texgen[i].mode == GL_SPHERE_MAP)
			sphere = true;
	float s = 0, t = 0;
	if (sphere) {
		float n[3];
		gl_texgen::eye_normal(mv.m, nrm, n);
		gl_texgen::sphere_map(eye, n, s, t);
	}
	for (int i = 0; i < 4; i++) {
		const TexGen &g = a.tu[u].texgen[i];
		if (!g.on)
			continue;
		switch (g.mode) {
		case GL_OBJECT_LINEAR:
			tex[i] = gl_texgen::plane(g.object_plane, pos);
			break;
		case GL_EYE_LINEAR:
			tex[i] = gl_texgen::plane(g.eye_plane, eye);
			break;
		case GL_SPHERE_MAP:
			if (i == 0)
				tex[0] = s;
			else if (i == 1)
				tex[1] = t;
			break;
		}
	}
}

// A vertex's colour and the texture coordinates of both units. pos and nrm
// are the object coordinates and normal, for texture coordinate generation.
void vtx_attribs(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	for (int i = 0; i < 4; i++)
		v.col[i] = clamp01(col[i]);
	memcpy(v.bcol, v.col, sizeof(v.bcol));
	for (int u = 0; u < MAX_UNITS; u++) {
		float gen[4];
		const float *in = tex[u];
		if (texgen_on(c, u)) {
			memcpy(gen, tex[u], sizeof(gen));
			gen_texcoords(c, u, pos, nrm, gen);
			in = gen;
		}
		// s, t and q are interpolated across a primitive and divided at each
		// pixel. Engines that transform their own vertices give positions
		// already projected and 1/w in q, for textures in perspective.
		float *stq = u == 0 ? v.stq : v.st1;
		if (c->texture_identity[u]) {
			stq[0] = in[0];
			stq[1] = in[1];
			stq[2] = in[3];
		} else {
			float t[4];
			transform(c->stacks[2 + u].back(), in, t);
			stq[0] = t[0];
			stq[1] = t[1];
			stq[2] = t[3];
		}
	}
}

// The lit colours of a vertex at object position pos, with normal nrm, in
// place of cur, the colour it would have had (colour material tracks it)
void light_vtx(Context *c, const float *pos, const float *nrm, const float *cur, Vtx &v)
{
	const Matrix &mv = c->stacks[0].back();
	float e[4];
	transform(mv, pos, e);
	const float w = e[3] != 0 ? e[3] : 1;
	const float eye[3] = {e[0] / w, e[1] / w, e[2] / w};
	float n[3];
	light::transform_normal(mv.m, nrm, n, c->a.normalize);
	float front[4], back[4];
	light::vertex_colour(c->a.lit, eye, n, cur, front, back);
	memcpy(v.col, front, sizeof(v.col));
	memcpy(v.bcol, back, sizeof(v.bcol));
}

// A vertex from the current values and a position in object coordinates
void make_vtx(Context *c, const float *pos, const float *nrm, const float *col, const float *const *tex, Vtx &v)
{
	transform(get_mvp(c), pos, v.c);
	float eye[4];
	transform(c->stacks[0].back(), pos, eye);
	v.ez = eye[2];
	vtx_attribs(c, pos, nrm, col, tex, v);
	if (c->a.lit.lighting)
		light_vtx(c, pos, nrm, col, v);
}

// Components of an array's element; false if the guest's memory is not there
bool read_array(const ArrayPtr &p, int i, float *out, bool normalize)
{
	const int size = type_size(p.type);
	const uint32 addr = p.ptr + (uint32)i * p.step();
	if (size == 0 || !readable(addr, p.size * size))
		return false;
	const uint8 *src = host_addr(addr);
	if (p.type == GL_FLOAT)
		for (int k = 0; k < p.size; k++)
			out[k] = bef(src + 4 * k);
	else
		for (int k = 0; k < p.size; k++)
			out[k] = read_value(src + k * size, p.type, normalize);
	return true;
}

// Element i of the enabled arrays; false if there is no vertex
bool array_element(Context *c, int i, Vtx &v, bool update_current)
{
	float col[4], tex[MAX_UNITS][4], nrm_a[4] = {0, 0, 0, 0};
	const float *colp = c->a.color, *nrmp = c->a.normal;
	const float *texp[MAX_UNITS];
	if (c->ca.color.on) {
		col[3] = 1;
		if (read_array(c->ca.color, i, col, true))
			colp = col;
	}
	for (int u = 0; u < MAX_UNITS; u++) {
		texp[u] = c->a.tu[u].texcoord;
		if (c->ca.texcoord[u].on) {
			tex[u][1] = tex[u][2] = 0;
			tex[u][3] = 1;
			if (read_array(c->ca.texcoord[u], i, tex[u], false))
				texp[u] = tex[u];
		}
	}
	// The normal is needed for texture coordinate generation and lighting,
	// and it is the current normal when update_current says so
	const bool gen = texgen_on(c, 0) || texgen_on(c, 1);
	if (c->ca.normal.on && (gen || c->a.lit.lighting || update_current)
		&& read_array(c->ca.normal, i, nrm_a, true))
		nrmp = nrm_a;
	if (update_current) {
		if (colp == col) {
			memcpy(c->a.color, col, sizeof(col));
			light::track_colour(c->a.lit, c->a.color);
		}
		for (int u = 0; u < MAX_UNITS; u++)
			if (texp[u] == tex[u])
				memcpy(c->a.tu[u].texcoord, tex[u], sizeof(tex[u]));
		if (nrmp == nrm_a)
			memcpy(c->a.normal, nrm_a, sizeof(nrm_a));
	}
	if (!c->ca.vertex.on)
		return false;

	// Positions of locked arrays are transformed once; texture coordinate
	// generation and lighting need the position itself, so it is read then
	float pos[4] = {0, 0, 0, 1};
	const int k = i - c->lock_first;
	const bool locked = c->lock_count && k >= 0 && k < c->lock_count;
	const bool stale = locked && c->lock_serial[k] != c->mvp_serial;
	if (!locked || stale || gen || c->a.lit.lighting) {
		if (!read_array(c->ca.vertex, i, pos, false))
			return false;
	}
	if (locked) {
		Vtx &cached = c->lock_cache[k];
		if (stale) {
			transform(get_mvp(c), pos, cached.c);
			float eye[4];
			transform(c->stacks[0].back(), pos, eye);
			cached.ez = eye[2];
			c->lock_serial[k] = c->mvp_serial;
		}
		memcpy(v.c, cached.c, sizeof(v.c));
		v.ez = cached.ez;
		vtx_attribs(c, pos, nrmp, colp, texp, v);
		if (c->a.lit.lighting)
			light_vtx(c, pos, nrmp, colp, v);
		return true;
	}

	make_vtx(c, pos, nrmp, colp, texp, v);
	return true;
}


// --- Primitives ---

const float W_MIN = 1e-5f;

// Distance of a vertex inside each clipping plane: 0 to 2 are w, near and
// far; from 3 on, the user clip planes of env, in order
inline float plane_dist(const Vtx &v, int plane, const Env &env)
{
	switch (plane) {
	case 0: return v.c[3] - W_MIN;		// w > 0
	case 1: return v.c[2] + v.c[3];		// z >= -w
	case 2: return v.c[3] - v.c[2];		// z <= w
	default: {
		const float *p = env.user[plane - 3];
		return p[0] * v.c[0] + p[1] * v.c[1] + p[2] * v.c[2] + p[3] * v.c[3];
	}
	}
}

inline bool needs_clip(const Vtx &v, const Env &env)
{
	if (v.c[3] < W_MIN || v.c[2] < -v.c[3] || v.c[2] > v.c[3])
		return true;
	for (int i = 0; i < env.nuser; i++)
		if (plane_dist(v, 3 + i, env) < 0)
			return true;
	return false;
}

void lerp(const Vtx &a, const Vtx &b, float t, Vtx &r)
{
	for (int i = 0; i < 4; i++) {
		r.c[i] = a.c[i] + t * (b.c[i] - a.c[i]);
		r.col[i] = a.col[i] + t * (b.col[i] - a.col[i]);
		r.bcol[i] = a.bcol[i] + t * (b.bcol[i] - a.bcol[i]);
	}
	for (int i = 0; i < 3; i++) {
		r.stq[i] = a.stq[i] + t * (b.stq[i] - a.stq[i]);
		r.st1[i] = a.st1[i] + t * (b.st1[i] - a.st1[i]);
	}
	r.ez = a.ez + t * (b.ez - a.ez);
}

// The fog factor OpenGL 1.1 gives a fragment at eye coordinate z, clamped to
// 0..1. z is taken as its absolute value, the distance from the eye along the
// view direction. Here it is evaluated per vertex.
float fog_factor(const Attribs &a, float ez)
{
	const float z = fabsf(ez);
	float f;
	if (a.fog_mode == GL_LINEAR) {
		const float d = a.fog_end - a.fog_start;
		// The spec does not say what start == end gives: 1 up to end, then 0
		f = d != 0 ? (a.fog_end - z) / d : (z <= a.fog_end ? 1.0f : 0.0f);
	} else if (a.fog_mode == GL_EXP2) {
		const float x = a.fog_density * z;
		f = expf(-x * x);
	} else
		f = expf(-a.fog_density * z);
	return f >= 0 ? clamp01(f) : 0;		// NaN gives 0
}


void to_window(Context *c, const Vtx &v, WinV &w)
{
	const float inv_w = 1.0f / v.c[3];
	const int32 *vp = c->a.viewport;
	w.x = vp[0] + (v.c[0] * inv_w + 1) * vp[2] * 0.5f;
	w.y = vp[1] + (v.c[1] * inv_w + 1) * vp[3] * 0.5f;
	w.z = (float)(c->a.depth_near + (v.c[2] * inv_w + 1) * 0.5 * (c->a.depth_far - c->a.depth_near));
	w.inv_w = inv_w;
	w.s = v.stq[0];
	w.t = v.stq[1];
	w.q = v.stq[2];
	w.s1 = v.st1[0];
	w.t1 = v.st1[1];
	w.q1 = v.st1[2];
	w.rq = 0;
	w.fog = c->a.fog ? fog_factor(c->a, v.ez) : 1;
	w.col = v.col;
	w.bcol = v.bcol;
}

// The texture coordinates of a primitive's vertices, ready for emit. The GPU
// divides what it interpolates by w only, so q goes into the 1/w it is
// given: u = s/w, v = t/w and 1/w' = q/w interpolate to s/q and t/q at each
// pixel. Scaling all of a primitive's s, t and q alike changes nothing, so
// they are scaled to make the largest q 1. Where q is 1 throughout, as for
// most programs, nothing changes. Untextured, or where q is 0 or of both
// signs, s and t are divided by q at the vertices instead, as before.
//
// q/w would weigh the colours too, where OpenGL has 1/w. So each vertex
// also gets rq = 1/q, and the shaders multiply its colours by it and divide
// what they interpolate by rq interpolated: colours by 1/w again. Where the
// smallest q is 1e-30 of the largest or less, rq stays 0 and q/w weighs the
// colours. So it does on Direct3D until dxc has rebuilt its shaders, which
// do not read rq before (see rave_gpu.cpp).
void projective(WinV *v, int n, const Env &env)
{
	bool ones = true;
	float qmax = 0;
	for (int i = 0; i < n; i++) {
		ones = ones && v[i].q == 1;
		if (fabsf(v[i].q) > fabsf(qmax))
			qmax = v[i].q;
	}
	if (ones)
		return;
	bool apart = env.textured && qmax != 0 && std::isfinite(qmax);
	for (int i = 0; i < n && apart; i++)
		apart = (v[i].q > 0) == (qmax > 0) && v[i].q != 0;
	if (apart) {
		const float k = 1 / qmax;
		bool rq = true;
		for (int i = 0; i < n; i++) {
			v[i].s *= k;
			v[i].t *= k;
			v[i].rq = qmax / v[i].q;
			rq = rq && v[i].rq < 1e30f;		// Else the colours times rq could overflow
			v[i].q = v[i].q == qmax ? 1 : v[i].q * k;
		}
		for (int i = 0; i < n && !rq; i++)
			v[i].rq = 0;
		return;
	}
	for (int i = 0; i < n; i++) {
		if (v[i].q != 0) {
			v[i].s /= v[i].q;
			v[i].t /= v[i].q;
		}
		v[i].q = 1;
	}
}

void emit(Context *c, const WinV &w, const float *col, const Env &env, float z_offset)
{
	rave_gpu::Vertex o;
	o.x = w.x;
	o.y = c->h - w.y;
	o.z = w.z + z_offset;
	o.inv_w = w.inv_w * w.q;
	o.r = col[0]; o.g = col[1]; o.b = col[2];
	o.a = env.alpha_one ? 1 : col[3];
	o.u = w.s * w.inv_w;
	o.v = w.t * w.inv_w;
	o.rq = w.rq;
	// Unit 1 is not folded by projective(): s/w, t/w and q/w are interpolated
	// without perspective, and the shader divides s by q
	o.u1 = w.s1 * w.inv_w;
	o.v1 = w.t1 * w.inv_w;
	o.g1 = w.q1 * w.inv_w;
	if (env.kd_color) {
		o.kr = col[0]; o.kg = col[1]; o.kb = col[2];
	} else
		o.kr = o.kg = o.kb = 1;
	if (env.ks_color) {
		o.sr = col[0]; o.sg = col[1]; o.sb = col[2];
	} else
		o.sr = o.sg = o.sb = 0;
	if (env.fog) {
		// Fog is the last step: f * colour + (1 - f) * fog colour. Where the
		// texture is drawn, the shader computes texture * kd + ks (with the
		// texture environment's decal mix before it), so kd and ks take the
		// factor and the fog colour; untextured, the colour itself does.
		const float f = w.fog, g = 1 - f;
		if (env.textured) {
			o.kr *= f; o.kg *= f; o.kb *= f;
			o.sr = o.sr * f + g * env.fog_rgb[0];
			o.sg = o.sg * f + g * env.fog_rgb[1];
			o.sb = o.sb * f + g * env.fog_rgb[2];
		} else {
			o.r = f * o.r + g * env.fog_rgb[0];
			o.g = f * o.g + g * env.fog_rgb[1];
			o.b = f * o.b + g * env.fog_rgb[2];
		}
	}
	c->out.push_back(o);
}

// The steepest slope of depth across a polygon, for glPolygonOffset
float depth_slope(const WinV *v, int n)
{
	for (int i = 1; i + 1 < n; i++) {
		const float ax = v[i].x - v[0].x, ay = v[i].y - v[0].y, az = v[i].z - v[0].z;
		const float bx = v[i + 1].x - v[0].x, by = v[i + 1].y - v[0].y, bz = v[i + 1].z - v[0].z;
		const float nz = ax * by - ay * bx;
		if (fabsf(nz) < 1e-6f)
			continue;
		const float dzdx = fabsf((ay * bz - az * by) / nz), dzdy = fabsf((az * bx - ax * bz) / nz);
		return dzdx > dzdy ? dzdx : dzdy;
	}
	return 0;
}

// The colour of a polygon's corner: the front colour, or the back one for a
// back face. A flat polygon takes its provoking vertex's colour instead.
inline const float *corner_colour(const WinV &w, const Vtx *flat, bool back)
{
	if (flat)
		return back ? flat->bcol : flat->col;
	return back ? w.bcol : w.col;
}

void draw_segment(Context *c, const WinV &a, const WinV &b, const float *col_a, const float *col_b, const Env &env, float width)
{
	float dx = b.x - a.x, dy = b.y - a.y;
	const float len = sqrtf(dx * dx + dy * dy);
	if (len < 1e-6f) {
		dx = 1;
		dy = 0;
	} else {
		dx /= len;
		dy /= len;
	}
	const float hw = (width < 1 ? 1 : width) * 0.5f;
	const float nx = -dy * hw, ny = dx * hw;
	WinV q[4] = {a, a, b, b};
	q[0].x += nx; q[0].y += ny;
	q[1].x -= nx; q[1].y -= ny;
	q[2].x -= nx; q[2].y -= ny;
	q[3].x += nx; q[3].y += ny;
	const float *cols[4] = {col_a, col_a, col_b, col_b};
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(c, q[order[i]], cols[order[i]], env, 0);
}

void draw_point_win(Context *c, const WinV &p, const float *col, const Env &env)
{
	const float hs = (c->a.point_size < 1 ? 1 : c->a.point_size) * 0.5f;
	WinV q[4] = {p, p, p, p};
	q[0].x -= hs; q[0].y -= hs;
	q[1].x += hs; q[1].y -= hs;
	q[2].x += hs; q[2].y += hs;
	q[3].x -= hs; q[3].y += hs;
	static const int order[6] = {0, 1, 2, 0, 2, 3};
	for (int i = 0; i < 6; i++)
		emit(c, q[order[i]], col, env, 0);
}

// A line in clip coordinates
void draw_line(Context *c, const Vtx &a0, const Vtx &b0, const float *flat, const Env &env)
{
	Vtx a = a0, b = b0;
	for (int plane = 0; plane < 3 + env.nuser; plane++) {
		const float da = plane_dist(a, plane, env), db = plane_dist(b, plane, env);
		if (da < 0 && db < 0)
			return;
		if (da < 0) {
			Vtx t;
			lerp(a, b, da / (da - db), t);
			a = t;
		} else if (db < 0) {
			Vtx t;
			lerp(b, a, db / (db - da), t);
			b = t;
		}
	}
	WinV wv[2];
	to_window(c, a, wv[0]);
	to_window(c, b, wv[1]);
	projective(wv, 2, env);
	const WinV &wa = wv[0], &wb = wv[1];
	draw_segment(c, wa, wb, flat ? flat : a.col, flat ? flat : b.col, env, c->a.line_width);
}

void draw_point(Context *c, const Vtx &v, const Env &env)
{
	if (needs_clip(v, env))
		return;
	WinV w;
	to_window(c, v, w);
	projective(&w, 1, env);
	draw_point_win(c, w, v.col, env);
}

// A polygon in clip coordinates; flat is the colour of all of it, or NULL
void draw_polygon(Context *c, const Vtx *const *in, int n, const Vtx *flat, const Env &env)
{
	if (n < 3)
		return;
	bool clip = false;
	for (int i = 0; i < n; i++)
		if (needs_clip(*in[i], env)) {
			clip = true;
			break;
		}

	std::vector<WinV> &win = c->win;
	win.clear();
	if (clip) {
		std::vector<Vtx> &src = c->clip_a, &dst = c->clip_b;
		src.clear();
		for (int i = 0; i < n; i++)
			src.push_back(*in[i]);
		for (int plane = 0; plane < 3 + env.nuser && src.size() >= 3; plane++) {
			dst.clear();
			for (size_t i = 0; i < src.size(); i++) {
				const Vtx &p = src[i], &q = src[(i + 1) % src.size()];
				const float dp = plane_dist(p, plane, env), dq = plane_dist(q, plane, env);
				if (dp >= 0)
					dst.push_back(p);
				if ((dp >= 0) != (dq >= 0)) {
					Vtx t;
					lerp(p, q, dp / (dp - dq), t);
					dst.push_back(t);
				}
			}
			src.swap(dst);
		}
		if (src.size() < 3)
			return;
		win.resize(src.size());
		for (size_t i = 0; i < src.size(); i++)
			to_window(c, src[i], win[i]);
		// The colours point into src, which stays put until the next polygon
	} else {
		win.resize(n);
		for (int i = 0; i < n; i++)
			to_window(c, *in[i], win[i]);
	}
	const int m = (int)win.size();
	projective(&win[0], m, env);

	// Which way it faces, from its area in window coordinates
	float area = 0;
	for (int i = 0; i < m; i++) {
		const WinV &p = win[i], &q = win[(i + 1) % m];
		area += p.x * q.y - q.x * p.y;
	}
	const bool front = (area > 0) == (c->a.front_face == GL_CCW);
	if (c->a.cull) {
		const uint32 cm = c->a.cull_mode;
		if (cm == GL_FRONT_AND_BACK || (cm == GL_FRONT && front) || (cm == GL_BACK && !front))
			return;
	}

	const bool back = !front;
	const uint32 mode = c->a.polygon_mode[front ? 0 : 1];
	bool offset = mode == GL_FILL ? c->a.offset_fill : mode == GL_LINE ? c->a.offset_line : c->a.offset_point;
	float z_offset = 0;
	if (offset && (c->a.offset_factor != 0 || c->a.offset_units != 0))
		z_offset = c->a.offset_factor * depth_slope(&win[0], m) + c->a.offset_units * (1.0f / (1 << 23));

	if (mode == GL_LINE) {
		for (int i = 0; i < m; i++) {
			WinV a = win[i], b = win[(i + 1) % m];
			a.z += z_offset;
			b.z += z_offset;
			draw_segment(c, a, b, corner_colour(a, flat, back), corner_colour(b, flat, back), env, c->a.line_width);
		}
		return;
	}
	if (mode == GL_POINT) {
		for (int i = 0; i < m; i++) {
			WinV p = win[i];
			p.z += z_offset;
			draw_point_win(c, p, corner_colour(p, flat, back), env);
		}
		return;
	}
	for (int i = 1; i + 1 < m; i++) {
		emit(c, win[0], corner_colour(win[0], flat, back), env, z_offset);
		emit(c, win[i], corner_colour(win[i], flat, back), env, z_offset);
		emit(c, win[i + 1], corner_colour(win[i + 1], flat, back), env, z_offset);
	}
}

// The enabled user clip planes for this drawing, in clip coordinates. A plane
// is kept in eye coordinates, as glClipPlane left it, and the eye coordinates
// of a vertex are its clip coordinates with the inverse projection applied.
// So the plane is p' times the inverse of the projection in effect now.
void user_planes(Context *c, Env &env)
{
	env.nuser = 0;
	Matrix pinv;
	bool have_inverse = false;
	for (int i = 0; i < 6; i++) {
		if (!c->a.clip_on[i])
			continue;
		if (!have_inverse) {
			// A singular projection maps everything onto a plane; there is no clipping then
			if (!invert(c->stacks[1].back(), pinv))
				return;
			have_inverse = true;
		}
		const float *p = c->a.clip_plane[i];
		float *q = env.user[env.nuser++];
		for (int j = 0; j < 4; j++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += p[k] * pinv.m[j * 4 + k];
			q[j] = s;
		}
	}
}

// Vertices as glBegin's mode puts them together
void draw_prims(Context *c, uint32 mode, const Vtx *v, int n)
{
	if (!c->target || n <= 0 || c->list_mode == GL_COMPILE)
		return;
	rave_gpu::State s;
	Env env;
	if (!make_state(c, s, env))
		return;
	user_planes(c, env);
	const bool flat = c->a.shade_model == GL_FLAT;
	c->out.clear();
	const Vtx *p[4];
	switch (mode) {
	case GL_POINTS:
		for (int i = 0; i < n; i++)
			draw_point(c, v[i], env);
		break;
	case GL_LINES:
		for (int i = 0; i + 1 < n; i += 2)
			draw_line(c, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		break;
	case GL_LINE_STRIP:
	case GL_LINE_LOOP:
		for (int i = 0; i + 1 < n; i++)
			draw_line(c, v[i], v[i + 1], flat ? v[i + 1].col : NULL, env);
		if (mode == GL_LINE_LOOP && n > 2)
			draw_line(c, v[n - 1], v[0], flat ? v[0].col : NULL, env);
		break;
	case GL_TRIANGLES:
		for (int i = 0; i + 2 < n; i += 3) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2];
			draw_polygon(c, p, 3, flat ? &v[i + 2] : NULL, env);
		}
		break;
	case GL_TRIANGLE_STRIP:
		for (int i = 0; i + 2 < n; i++) {
			if (i & 1) {
				p[0] = &v[i + 1]; p[1] = &v[i];
			} else {
				p[0] = &v[i]; p[1] = &v[i + 1];
			}
			p[2] = &v[i + 2];
			draw_polygon(c, p, 3, flat ? &v[i + 2] : NULL, env);
		}
		break;
	case GL_TRIANGLE_FAN:
		for (int i = 1; i + 1 < n; i++) {
			p[0] = &v[0]; p[1] = &v[i]; p[2] = &v[i + 1];
			draw_polygon(c, p, 3, flat ? &v[i + 1] : NULL, env);
		}
		break;
	case GL_QUADS:
		for (int i = 0; i + 3 < n; i += 4) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 2]; p[3] = &v[i + 3];
			draw_polygon(c, p, 4, flat ? &v[i + 3] : NULL, env);
		}
		break;
	case GL_QUAD_STRIP:
		for (int i = 0; i + 3 < n; i += 2) {
			p[0] = &v[i]; p[1] = &v[i + 1]; p[2] = &v[i + 3]; p[3] = &v[i + 2];
			draw_polygon(c, p, 4, flat ? &v[i + 3] : NULL, env);
		}
		break;
	case GL_POLYGON: {
		std::vector<const Vtx *> pp(n);
		for (int i = 0; i < n; i++)
			pp[i] = &v[i];
		draw_polygon(c, &pp[0], n, flat ? &v[0] : NULL, env);
		break;
	}
	}
	if (!c->out.empty())
		rave_gpu::Draw(c->target, s, &c->out[0], (int)c->out.size());
}

void clear(Context *c, uint32 mask)
{
	if (mask & GL_ACCUM_BUFFER_BIT)
		Missing("the accumulation buffer");
	if (!c->target || c->list_mode == GL_COMPILE)
		return;
	const Attribs &a = c->a;
	const bool any_color = a.color_mask[0] || a.color_mask[1] || a.color_mask[2] || (a.color_mask[3] && c->format.alpha);
	const bool color = (mask & GL_COLOR_BUFFER_BIT) && any_color;
	const bool depth = (mask & GL_DEPTH_BUFFER_BIT) && c->format.depth && a.depth_mask;
	// The stencil clears to its clear value under the write mask
	const uint8 stencil_wmask = (uint8)a.stencil_writemask;
	const uint8 stencil_value = (uint8)a.clear_stencil;
	const bool stencil = (mask & GL_STENCIL_BUFFER_BIT) && c->stencil_ok && stencil_wmask != 0;
	if (!color && !depth && !stencil)
		return;

	rave_gpu::State s;
	set_scissor(c, s, false);
	const bool whole = s.sx <= 0 && s.sy <= 0 && s.sx + s.sw >= c->w && s.sy + s.sh >= c->h;
	const bool all_color = a.color_mask[0] && a.color_mask[1] && a.color_mask[2];
	float argb[4] = {c->format.alpha ? clamp01(a.clear_color[3]) : 1, clamp01(a.clear_color[0]),
		clamp01(a.clear_color[1]), clamp01(a.clear_color[2])};
	if (whole && (!color || all_color) && (!depth || a.clear_depth >= 1) && (!stencil || stencil_wmask == 0xff)) {
		rave_gpu::Clear(c->target, color, depth, argb, stencil, stencil_value);
		return;
	}

	// Part of the target, or not all of it: a rectangle that writes what is cleared
	s.z_func = depth ? 7 : 0;
	s.z_write = depth;
	s.src_factor = rave_gpu::BF_ONE;
	s.dst_factor = rave_gpu::BF_ZERO;
	s.color_mask_off = color ? (a.color_mask[0] ? 0 : 1) | (a.color_mask[1] ? 0 : 2) | (a.color_mask[2] ? 0 : 4)
		| (a.color_mask[3] && c->format.alpha ? 0 : 8) : 0xf;
	if (stencil) {
		// Always passes, and replaces the stencil value where the write mask allows
		s.stencil_test = true;
		s.stencil_func = 7;
		s.stencil_ref = stencil_value;
		s.stencil_write = stencil_wmask;
		s.stencil_fail = s.stencil_zfail = s.stencil_zpass = rave_gpu::SO_REPLACE;
	}
	const float z = (float)(a.clear_depth < 0 ? 0 : a.clear_depth > 1 ? 1 : a.clear_depth);
	rave_gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	const float x0 = s.sx, y0 = s.sy, x1 = s.sx + s.sw, y1 = s.sy + s.sh;
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i]; q[i].y = ys[i]; q[i].z = z; q[i].inv_w = 1;
		q[i].r = argb[1]; q[i].g = argb[2]; q[i].b = argb[3]; q[i].a = argb[0];
		q[i].kr = q[i].kg = q[i].kb = 1;
	}
	const rave_gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	rave_gpu::Draw(c->target, s, tri, 6);
}


// --- Queries ---

// Whether a capability is on: GL_TEXTURE_2D is per unit
bool capability(const Context *c, uint32 cap)
{
	if (cap == GL_TEXTURE_2D)
		return c->a.tu[c->active_unit].texture_2d;
	return c->a.enabled.count(cap) != 0;
}

// Values of a glGet query, and whether they are colours (which glGetIntegerv
// scales). Returns how many, or 0 for a name we do not know.
int get_values(Context *c, uint32 pname, double *v, bool &is_color)
{
	const Format &f = c->format;
	const Attribs &a = c->a;
	const uint32 sbits = c->stencil_ok ? 0xff : 0;		// The stencil bits the target has
	const int color_bits = f.color == 16 ? 5 : 8;
	is_color = false;
	switch (pname) {
	case GL_MAX_TEXTURE_SIZE: v[0] = MAX_TEXTURE_SIZE; return 1;
	case GL_MAX_LIGHTS: v[0] = 8; return 1;
	case GL_FOG_MODE: v[0] = a.fog_mode; return 1;
	case GL_FOG_DENSITY: v[0] = a.fog_density; return 1;
	case GL_FOG_START: v[0] = a.fog_start; return 1;
	case GL_FOG_END: v[0] = a.fog_end; return 1;
	case GL_FOG_COLOR:
		for (int i = 0; i < 4; i++)
			v[i] = a.fog_color[i];
		is_color = true;
		return 4;
	case GL_MAX_CLIP_PLANES: v[0] = 6; return 1;
	case GL_MAX_EVAL_ORDER: v[0] = 8; return 1;
	case GL_MAX_LIST_NESTING: v[0] = 64; return 1;
	case GL_MAX_PIXEL_MAP_TABLE: v[0] = 256; return 1;
	case GL_MAX_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: v[0] = ATTRIB_DEPTH; return 1;
	case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = STACK_DEPTH[0]; return 1;
	case GL_MAX_NAME_STACK_DEPTH: v[0] = 64; return 1;
	case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = STACK_DEPTH[1]; return 1;
	case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = STACK_DEPTH[2]; return 1;
	case GL_MAX_VIEWPORT_DIMS: v[0] = v[1] = 2048; return 2;
	case GL_MAX_TEXTURE_UNITS_ARB: v[0] = units_available(); return 1;
	case GL_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->active_unit; return 1;
	case GL_CLIENT_ACTIVE_TEXTURE_ARB: v[0] = GL_TEXTURE0_ARB + c->ca.client_unit; return 1;
	case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
	case GL_INDEX_BITS: v[0] = 0; return 1;
	case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = color_bits; return 1;
	case GL_ALPHA_BITS: v[0] = f.alpha; return 1;
	case GL_DEPTH_BITS: v[0] = f.depth; return 1;
	case GL_STENCIL_BITS: v[0] = c->stencil_ok ? f.stencil : 0; return 1;
	case GL_STENCIL_CLEAR_VALUE: v[0] = (uint8)a.clear_stencil & sbits; return 1;
	case GL_STENCIL_FUNC: v[0] = a.stencil_func; return 1;
	case GL_STENCIL_VALUE_MASK: v[0] = a.stencil_value_mask & sbits; return 1;
	case GL_STENCIL_REF: v[0] = a.stencil_ref; return 1;
	case GL_STENCIL_FAIL: v[0] = a.stencil_fail; return 1;
	case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = a.stencil_zfail; return 1;
	case GL_STENCIL_PASS_DEPTH_PASS: v[0] = a.stencil_zpass; return 1;
	case GL_STENCIL_WRITEMASK: v[0] = a.stencil_writemask & sbits; return 1;
	case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
		v[0] = 0; return 1;
	case GL_AUX_BUFFERS: v[0] = 0; return 1;
	case GL_RGBA_MODE: v[0] = 1; return 1;
	case GL_DOUBLEBUFFER: v[0] = f.double_buffer; return 1;
	case GL_STEREO: v[0] = 0; return 1;
	case GL_VIEWPORT: for (int i = 0; i < 4; i++) v[i] = a.viewport[i]; return 4;
	case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) v[i] = a.scissor_box[i]; return 4;
	case GL_DEPTH_RANGE: v[0] = a.depth_near; v[1] = a.depth_far; return 2;
	case GL_MATRIX_MODE: v[0] = GL_MODELVIEW + c->matrix_mode; return 1;
	case GL_MODELVIEW_MATRIX: case GL_PROJECTION_MATRIX: case GL_TEXTURE_MATRIX: {
		const Matrix &m = c->stacks[stack_index(c, pname - GL_MODELVIEW_MATRIX)].back();
		for (int i = 0; i < 16; i++)
			v[i] = m.m[i];
		return 16;
	}
	case GL_MODELVIEW_STACK_DEPTH: case GL_PROJECTION_STACK_DEPTH: case GL_TEXTURE_STACK_DEPTH:
		v[0] = (double)c->stacks[stack_index(c, pname - GL_MODELVIEW_STACK_DEPTH)].size(); return 1;
	case GL_CURRENT_COLOR: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.color[i]; return 4;
	case GL_CURRENT_TEXTURE_COORDS: for (int i = 0; i < 4; i++) v[i] = a.tu[c->active_unit].texcoord[i]; return 4;
	case GL_COLOR_CLEAR_VALUE: is_color = true; for (int i = 0; i < 4; i++) v[i] = a.clear_color[i]; return 4;
	case GL_COLOR_WRITEMASK: for (int i = 0; i < 4; i++) v[i] = a.color_mask[i]; return 4;
	case GL_DEPTH_CLEAR_VALUE: v[0] = a.clear_depth; return 1;
	case GL_DEPTH_FUNC: v[0] = a.depth_func; return 1;
	case GL_DEPTH_WRITEMASK: v[0] = a.depth_mask; return 1;
	case GL_BLEND_SRC: v[0] = a.blend_src; return 1;
	case GL_BLEND_DST: v[0] = a.blend_dst; return 1;
	case GL_ALPHA_TEST_FUNC: v[0] = a.alpha_func; return 1;
	case GL_ALPHA_TEST_REF: v[0] = a.alpha_ref; return 1;
	case GL_CULL_FACE_MODE: v[0] = a.cull_mode; return 1;
	case GL_FRONT_FACE: v[0] = a.front_face; return 1;
	case GL_SHADE_MODEL: v[0] = a.shade_model; return 1;
	case GL_POLYGON_MODE: v[0] = a.polygon_mode[0]; v[1] = a.polygon_mode[1]; return 2;
	case GL_POLYGON_OFFSET_FACTOR: v[0] = a.offset_factor; return 1;
	case GL_POLYGON_OFFSET_UNITS: v[0] = a.offset_units; return 1;
	case GL_LINE_WIDTH: v[0] = a.line_width; return 1;
	case GL_POINT_SIZE: v[0] = a.point_size; return 1;
	case GL_DRAW_BUFFER: v[0] = a.draw_buffer; return 1;
	case GL_READ_BUFFER: v[0] = a.read_buffer; return 1;
	case GL_TEXTURE_BINDING_2D: v[0] = a.tu[c->active_unit].bound_2d; return 1;
	case GL_TEXTURE_BINDING_1D: v[0] = 0; return 1;
	case GL_UNPACK_SWAP_BYTES: v[0] = c->ca.unpack_swap; return 1;
	case GL_UNPACK_LSB_FIRST: v[0] = c->ca.unpack_lsb; return 1;
	case GL_UNPACK_ALIGNMENT: v[0] = c->ca.unpack_alignment; return 1;
	case GL_UNPACK_ROW_LENGTH: v[0] = c->ca.unpack_row_length; return 1;
	case GL_UNPACK_SKIP_ROWS: v[0] = c->ca.unpack_skip_rows; return 1;
	case GL_UNPACK_SKIP_PIXELS: v[0] = c->ca.unpack_skip_pixels; return 1;
	case GL_PACK_SWAP_BYTES: v[0] = c->ca.pack_swap; return 1;
	case GL_PACK_LSB_FIRST: v[0] = c->ca.pack_lsb; return 1;
	case GL_PACK_ALIGNMENT: v[0] = c->ca.pack_alignment; return 1;
	case GL_PACK_ROW_LENGTH: v[0] = c->ca.pack_row_length; return 1;
	case GL_PACK_SKIP_ROWS: v[0] = c->ca.pack_skip_rows; return 1;
	case GL_PACK_SKIP_PIXELS: v[0] = c->ca.pack_skip_pixels; return 1;
	}
	// Capabilities read as booleans
	if (pname == GL_DEPTH_TEST || pname == GL_BLEND || pname == GL_ALPHA_TEST || pname == GL_CULL_FACE
		|| pname == GL_TEXTURE_2D || pname == GL_SCISSOR_TEST || pname == GL_LIGHTING || pname == GL_FOG
		|| pname == GL_STENCIL_TEST || pname == GL_POLYGON_OFFSET_FILL || (pname >= GL_VERTEX_ARRAY && pname <= GL_EDGE_FLAG_ARRAY)
		|| (pname >= GL_TEXTURE_GEN_S && pname <= GL_TEXTURE_GEN_Q)) {
		v[0] = capability(c, pname) ? 1 : 0;
		return 1;
	}
	return 0;
}

void get(Context *c, int f, uint32 pname, uint32 dst)
{
	double v[16];
	bool is_color;
	const int n = get_values(c, pname, v, is_color);
	if (n == 0) {
		Note("unknown query 0x%x", pname);
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (dst == 0 || !readable(dst, n * 8))
		return;
	for (int i = 0; i < n; i++) {
		if (f == F_glGetIntegerv) {
			int32 x = is_color ? (int32)(v[i] * 2147483647.0) : (int32)floor(v[i] + 0.5);
			WriteMacInt32(dst + 4 * i, x);
		} else if (f == F_glGetBooleanv)
			WriteMacInt8(dst + i, v[i] != 0);
		else if (f == F_glGetFloatv) {
			float x = (float)v[i];
			uint32 bits;
			memcpy(&bits, &x, 4);
			WriteMacInt32(dst + 4 * i, bits);
		} else {
			uint64 bits;
			memcpy(&bits, &v[i], 8);
			WriteMacInt32(dst + 8 * i, (uint32)(bits >> 32));
			WriteMacInt32(dst + 8 * i + 4, (uint32)bits);
		}
	}
}

void write_float(uint32 addr, float x)
{
	uint32 bits;
	memcpy(&bits, &x, 4);
	WriteMacInt32(addr, bits);
}


// --- Lighting ---

// How many values a light parameter takes, 0 for a name it does not have
int light_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION:
		return 4;
	case GL_SPOT_DIRECTION:
		return 3;
	case GL_SPOT_EXPONENT: case GL_SPOT_CUTOFF: case GL_CONSTANT_ATTENUATION:
	case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		return 1;
	}
	return 0;
}

// How many values a material parameter takes; COLOR_INDEXES is accepted and not used
int material_count(uint32 pname)
{
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE:
		return 4;
	case GL_SHININESS:
		return 1;
	case GL_COLOR_INDEXES:
		return 3;
	}
	return 0;
}

// The values of a parameter call: n of them, floats, or integers (which are
// normalised when they are colours). False, with an error, if they are not in RAM.
bool read_params(Context *c, uint32 addr, int n, bool ints, bool colour, float *out)
{
	if (addr == 0 || !readable(addr, 4 * n)) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const uint8 *p = Mac2HostAddr(addr);
	for (int k = 0; k < n; k++)
		out[k] = ints ? read_value(p + 4 * k, GL_INT, colour) : bef(p + 4 * k);
	return true;
}

void copy4(float *dst, const float *src)
{
	memcpy(dst, src, 4 * sizeof(float));
}

// glLight: n is the number of values v holds, which must be the number pname takes
void light_param(Context *c, uint32 light, uint32 pname, const float *v, int n)
{
	if (light < GL_LIGHT0 || light >= GL_LIGHT0 + light::LIGHTS || light_count(pname) != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	light::Light &l = c->a.lit.light[light - GL_LIGHT0];
	const Matrix &mv = c->stacks[0].back();
	switch (pname) {
	case GL_AMBIENT: copy4(l.ambient, v); break;
	case GL_DIFFUSE: copy4(l.diffuse, v); break;
	case GL_SPECULAR: copy4(l.specular, v); break;
	case GL_POSITION:
		// Eye coordinates, as the modelview is now
		transform(mv, v, l.pos);
		break;
	case GL_SPOT_DIRECTION:
		light::transform_normal(mv.m, v, l.dir, true);
		break;
	case GL_SPOT_EXPONENT:
		if (v[0] < 0 || v[0] > 128) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.exponent = v[0];
		break;
	case GL_SPOT_CUTOFF:
		if ((v[0] < 0 || v[0] > 90) && v[0] != 180) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		l.cutoff = v[0];
		break;
	case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		if (v[0] < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		if (pname == GL_CONSTANT_ATTENUATION) l.kc = v[0];
		else if (pname == GL_LINEAR_ATTENUATION) l.kl = v[0];
		else l.kq = v[0];
		break;
	}
}

// glLightModel
void light_model_param(Context *c, uint32 pname, const float *v, int n)
{
	if (pname == GL_LIGHT_MODEL_AMBIENT) {
		if (n != 4) {
			set_error(c, GL_INVALID_ENUM);
			return;
		}
		copy4(c->a.lit.ambient, v);
	} else if ((pname == GL_LIGHT_MODEL_LOCAL_VIEWER || pname == GL_LIGHT_MODEL_TWO_SIDE) && n == 1) {
		if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
			c->a.lit.local_viewer = v[0] != 0;
		else
			c->a.lit.two_side = v[0] != 0;
	} else
		set_error(c, GL_INVALID_ENUM);
}

// glMaterial, for the faces given (GL_FRONT, GL_BACK or both)
void material_param(Context *c, uint32 face, uint32 pname, const float *v, int n)
{
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	const int count = material_count(pname);
	if (count != n) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_SHININESS && (v[0] < 0 || v[0] > 128)) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	light::Material *m[2];
	int nm = 0;
	if (face != GL_BACK)
		m[nm++] = &c->a.lit.front;
	if (face != GL_FRONT)
		m[nm++] = &c->a.lit.back;
	for (int i = 0; i < nm; i++) {
		light::Material &mat = *m[i];
		switch (pname) {
		case GL_AMBIENT: copy4(mat.ambient, v); break;
		case GL_DIFFUSE: copy4(mat.diffuse, v); break;
		case GL_AMBIENT_AND_DIFFUSE: copy4(mat.ambient, v); copy4(mat.diffuse, v); break;
		case GL_SPECULAR: copy4(mat.specular, v); break;
		case GL_EMISSION: copy4(mat.emission, v); break;
		case GL_SHININESS: mat.shininess = v[0]; break;
		}
	}
}

// glColorMaterial: which faces and properties follow glColor while enabled
void color_material(Context *c, uint32 face, uint32 mode)
{
	light::State &l = c->a.lit;
	if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	int props;
	switch (mode) {
	case GL_AMBIENT: props = light::CM_AMBIENT; break;
	case GL_DIFFUSE: props = light::CM_DIFFUSE; break;
	case GL_SPECULAR: props = light::CM_SPECULAR; break;
	case GL_EMISSION: props = light::CM_EMISSION; break;
	case GL_AMBIENT_AND_DIFFUSE: props = light::CM_AMBIENT | light::CM_DIFFUSE; break;
	default:
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	l.cm_front = face != GL_BACK;
	l.cm_back = face != GL_FRONT;
	l.cm_props = props;
	light::track_colour(l, c->a.color);
}


// --- glFog ---

// One glFog value: the parameter's name, its float value, and the value as an
// enum (GL_FOG_MODE takes one)
void set_fog(Context *c, uint32 pname, float v, uint32 e)
{
	Attribs &st = c->a;
	switch (pname) {
	case GL_FOG_MODE:
		if (e == GL_LINEAR || e == GL_EXP || e == GL_EXP2)
			st.fog_mode = e;
		else
			set_error(c, GL_INVALID_ENUM);
		break;
	case GL_FOG_DENSITY: st.fog_density = v; break;
	case GL_FOG_START: st.fog_start = v; break;
	case GL_FOG_END: st.fog_end = v; break;
	case GL_FOG_INDEX: break;		// Colour index fog: this is RGBA only
	default: set_error(c, GL_INVALID_ENUM); break;	// Including GL_FOG_COLOR, which takes glFogfv
	}
}

// --- glEnable ---

void set_enabled(Context *c, uint32 cap, bool on)
{
	Attribs &a = c->a;
	if (cap == GL_TEXTURE_2D) {
		a.tu[c->active_unit].texture_2d = on;
		return;
	}
	if (on)
		a.enabled.insert(cap);
	else
		a.enabled.erase(cap);
	if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) {
		a.clip_on[cap - GL_CLIP_PLANE0] = on;
		return;
	}
	switch (cap) {
	case GL_DEPTH_TEST: a.depth_test = on; break;
	case GL_STENCIL_TEST: a.stencil_test = on; break;
	case GL_BLEND: a.blend = on; break;
	case GL_ALPHA_TEST: a.alpha_test = on; break;
	case GL_CULL_FACE: a.cull = on; break;
	case GL_SCISSOR_TEST: a.scissor_test = on; break;
	case GL_POLYGON_OFFSET_FILL: a.offset_fill = on; break;
	case GL_POLYGON_OFFSET_LINE: a.offset_line = on; break;
	case GL_POLYGON_OFFSET_POINT: a.offset_point = on; break;
	case GL_LIGHTING: a.lit.lighting = on; break;
	case GL_NORMALIZE: a.normalize = on; break;
	case GL_COLOR_MATERIAL:
		a.lit.colour_material = on;
		light::track_colour(a.lit, a.color);
		break;
	case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
		a.tu[c->active_unit].texgen[cap - GL_TEXTURE_GEN_S].on = on;
		break;
	case GL_FOG: a.fog = on; break;
	default:
		if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + light::LIGHTS) {
			a.lit.light[cap - GL_LIGHT0].on = on;
			break;
		}
		if (!on)
			break;
		if (cap == GL_TEXTURE_1D) Missing("1D textures");
		else if (cap == GL_COLOR_LOGIC_OP) Missing("logic ops");
		break;
	}
}

// --- glTexGen ---

void write_double(uint32 addr, double x)
{
	uint64 bits;
	memcpy(&bits, &x, 8);
	WriteMacInt32(addr, (uint32)(bits >> 32));
	WriteMacInt32(addr + 4, (uint32)bits);
}

// glTexGen{dfi} and glTexGen{dfi}v. An eye plane is taken through the
// inverse of the modelview matrix as it is now, as the spec says; a
// singular matrix leaves the plane as given.
void tex_gen(Context *c, int f, const Arg *a)
{
	const bool vec = f == F_glTexGendv || f == F_glTexGenfv || f == F_glTexGeniv;
	const bool dbl = f == F_glTexGend || f == F_glTexGendv;
	const bool integer = f == F_glTexGeni || f == F_glTexGeniv;
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)
		|| (!vec && pname != GL_TEXTURE_GEN_MODE)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	TexGen &g = c->a.tu[c->active_unit].texgen[coord - GL_S];
	const int n = pname == GL_TEXTURE_GEN_MODE ? 1 : 4;
	double v[4] = {0, 0, 0, 0};
	if (vec) {
		if (a[2].u == 0 || !readable(a[2].u, n * (dbl ? 8 : 4)))
			return;
		const uint8 *p = host_addr(a[2].u);
		for (int i = 0; i < n; i++)
			v[i] = dbl ? bed(p + 8 * i) : integer ? (double)(int32)be32(p + 4 * i) : (double)bef(p + 4 * i);
	} else
		v[0] = integer ? (double)(int32)a[2].u : a[2].d;

	if (pname == GL_TEXTURE_GEN_MODE) {
		const uint32 mode = (uint32)(int32)v[0];
		if (mode != GL_EYE_LINEAR && mode != GL_OBJECT_LINEAR && mode != GL_SPHERE_MAP)
			set_error(c, GL_INVALID_ENUM);
		else
			g.mode = mode;
		return;
	}
	float p[4];
	for (int i = 0; i < 4; i++)
		p[i] = (float)v[i];
	if (pname == GL_OBJECT_PLANE)
		memcpy(g.object_plane, p, sizeof(p));
	else {
		float inv[16];
		if (gl_texgen::invert(c->stacks[0].back().m, inv))
			gl_texgen::through_inverse(inv, p, g.eye_plane);
		else
			memcpy(g.eye_plane, p, sizeof(p));
	}
}

// glGetTexGen{dfi}v
void tex_gen_get(Context *c, int f, const Arg *a)
{
	const bool dbl = f == F_glGetTexGendv, integer = f == F_glGetTexGeniv;
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	const TexGen &g = c->a.tu[c->active_unit].texgen[coord - GL_S];
	double v[4] = {0, 0, 0, 0};
	int n = 1;
	if (pname == GL_TEXTURE_GEN_MODE)
		v[0] = g.mode;
	else {
		n = 4;
		for (int i = 0; i < 4; i++)
			v[i] = pname == GL_OBJECT_PLANE ? g.object_plane[i] : g.eye_plane[i];
	}
	if (a[2].u == 0 || !readable(a[2].u, n * (dbl ? 8 : 4)))
		return;
	for (int i = 0; i < n; i++) {
		if (dbl)
			write_double(a[2].u + 8 * i, v[i]);
		else if (integer)
			WriteMacInt32(a[2].u + 4 * i, (uint32)(int32)floor(v[i] + 0.5));
		else
			write_float(a[2].u + 4 * i, (float)v[i]);
	}
}

ArrayPtr *client_array(Context *c, uint32 array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return &c->ca.vertex;
	case GL_COLOR_ARRAY: return &c->ca.color;
	case GL_TEXTURE_COORD_ARRAY: return &c->ca.texcoord[c->ca.client_unit];
	case GL_NORMAL_ARRAY: return &c->ca.normal;
	}
	return NULL;
}


// --- The variants of glVertex, glColor and the rest ---

void parse_immediate()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	static const struct { const char *prefix; uint8 what; } kinds[] = {
		{"glVertex", IM_VERTEX}, {"glColor", IM_COLOR}, {"glTexCoord", IM_TEXCOORD}, {"glNormal", IM_NORMAL},
		{"glMultiTexCoord", IM_MULTITEXCOORD}, {"glRasterPos", IM_RASTERPOS}, {"glIndex", IM_INDEX}
	};
	for (int f = 0; f < F_COUNT; f++) {
		const char *name = names[f];
		for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			const size_t len = strlen(kinds[k].prefix);
			if (strncmp(name, kinds[k].prefix, len) != 0)
				continue;
			const char *p = name + len;
			Immediate im;
			im.what = kinds[k].what;
			if (*p >= '1' && *p <= '4')
				im.count = *p++ - '0';
			else if (im.what == IM_INDEX)
				im.count = 1;
			else
				break;						// glColorPointer and the like
			if (strncmp(p, "ub", 2) == 0) { im.type = GL_UNSIGNED_BYTE; p += 2; }
			else if (strncmp(p, "us", 2) == 0) { im.type = GL_UNSIGNED_SHORT; p += 2; }
			else if (strncmp(p, "ui", 2) == 0) { im.type = GL_UNSIGNED_INT; p += 2; }
			else if (*p == 'b') { im.type = GL_BYTE; p++; }
			else if (*p == 's') { im.type = GL_SHORT; p++; }
			else if (*p == 'i') { im.type = GL_INT; p++; }
			else if (*p == 'f') { im.type = GL_FLOAT; p++; }
			else if (*p == 'd') { im.type = GL_DOUBLE; p++; }
			else break;
			im.vector = *p == 'v';
			immediate[f] = im;
			break;
		}
	}
}

// The values of a call to one of them
int immediate_values(const Immediate &im, const Arg *a, float *v)
{
	const bool normalize = im.what == IM_COLOR || im.what == IM_NORMAL;
	if (im.vector) {
		const uint32 addr = a[0].u;
		const int size = type_size(im.type);
		if (addr == 0 || !readable(addr, im.count * size))
			return 0;
		const uint8 *p = host_addr(addr);
		for (int i = 0; i < im.count; i++)
			v[i] = read_value(p + i * size, im.type, normalize);
		return im.count;
	}
	for (int i = 0; i < im.count; i++) {
		const uint32 u = a[i].u;
		switch (im.type) {
		case GL_BYTE: { const int x = (int8)u; v[i] = normalize ? (2 * x + 1) / 255.0f : x; break; }
		case GL_UNSIGNED_BYTE: v[i] = normalize ? (u & 0xff) / 255.0f : (u & 0xff); break;
		case GL_SHORT: { const int x = (int16)u; v[i] = normalize ? (2 * x + 1) / 65535.0f : x; break; }
		case GL_UNSIGNED_SHORT: v[i] = normalize ? (u & 0xffff) / 65535.0f : (u & 0xffff); break;
		case GL_INT: v[i] = normalize ? (float)((2.0 * (int32)u + 1) / 4294967295.0) : (int32)u; break;
		case GL_UNSIGNED_INT: v[i] = normalize ? (float)(u / 4294967295.0) : u; break;
		default: v[i] = (float)a[i].d; break;
		}
	}
	return im.count;
}

void raster_pos(Context *c, const float *v);

void call_immediate(Context *c, int f, const Arg *a)
{
	const Immediate &im = immediate[f];
	float v[4] = {0, 0, 0, 1};
	switch (im.what) {
	case IM_VERTEX: {
		if (!immediate_values(im, a, v))
			return;
		if (!c->in_begin)
			return;
		Vtx x;
		const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
		make_vtx(c, v, c->a.normal, c->a.color, cur, x);
		c->prim.push_back(x);
		break;
	}
	case IM_COLOR:
		if (im.count == 3)
			v[3] = 1;
		if (immediate_values(im, a, v)) {
			memcpy(c->a.color, v, sizeof(v));
			light::track_colour(c->a.lit, c->a.color);
		}
		break;
	case IM_TEXCOORD:		// Unit 0, as ARB_multitexture has it
		if (immediate_values(im, a, v))
			memcpy(c->a.tu[0].texcoord, v, sizeof(v));
		break;
	case IM_MULTITEXCOORD:
		if (immediate_values(im, a + 1, v)) {
			const uint32 unit = a[0].u - GL_TEXTURE0_ARB;
			if (a[0].u >= GL_TEXTURE0_ARB && unit < (uint32)units_available())
				memcpy(c->a.tu[unit].texcoord, v, sizeof(v));
			else
				set_error(c, GL_INVALID_ENUM);
		}
		break;
	case IM_NORMAL:
		if (immediate_values(im, a, v))
			memcpy(c->a.normal, v, sizeof(c->a.normal));
		break;
	case IM_RASTERPOS:
		if (immediate_values(im, a, v))
			raster_pos(c, v);
		break;
	case IM_INDEX:
		break;
	}
}


// --- Display lists ---

// Calls that a display list does not keep: they act even while one is compiled
bool not_listed(int f)
{
	switch (f) {
	case F_glGetError: case F_glGetString: case F_glGetIntegerv: case F_glGetBooleanv: case F_glGetFloatv:
	case F_glGetDoublev: case F_glIsEnabled: case F_glIsList: case F_glIsTexture: case F_glGenLists:
	case F_glGenTextures: case F_glDeleteLists: case F_glDeleteTextures: case F_glEndList: case F_glFlush:
	case F_glFinish: case F_glVertexPointer: case F_glColorPointer: case F_glTexCoordPointer:
	case F_glNormalPointer: case F_glEnableClientState: case F_glDisableClientState: case F_glPixelStorei:
	case F_glPixelStoref: case F_glReadPixels: case F_glAreTexturesResident: case F_glGetTexParameterfv:
	case F_glGetTexParameteriv: case F_glGetTexEnvfv: case F_glGetTexEnviv: case F_glGetTexLevelParameteriv:
	case F_glGetTexLevelParameterfv: case F_glGetPointerv: case F_glPushClientAttrib: case F_glPopClientAttrib:
	case F_glLockArraysEXT: case F_glUnlockArraysEXT:
	case F_glGetClipPlane: case F_glGetLightfv: case F_glGetLightiv: case F_glGetMapdv: case F_glGetMapfv:
	case F_glGetMapiv: case F_glGetMaterialfv: case F_glGetMaterialiv: case F_glGetPixelMapfv:
	case F_glGetPixelMapuiv: case F_glGetPixelMapusv: case F_glGetPolygonStipple: case F_glGetTexGendv:
	case F_glGetTexGenfv: case F_glGetTexGeniv: case F_glGetTexImage: case F_glFeedbackBuffer:
	case F_glSelectBuffer: case F_glRenderMode:
		return true;
	}
	return false;
}


// --- Display lists: recording ---

const int MAX_LIST_DEPTH = 64;						// glCallList inside glCallList, as GL_MAX_LIST_NESTING
const uint64 COPY_LIMIT = 16u << 20;				// Bytes in one copy of guest memory
const uint64 BLOB_LIMIT = 64u << 20;				// Bytes of copies in one list

// Bytes per name in glCallLists, for its type; 0 if the type is not one
int name_size(uint32 type)
{
	switch (type) {
	case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
	case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
	case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
	case GL_2_BYTES: return 2;
	case GL_3_BYTES: return 3;
	case GL_4_BYTES: return 4;
	}
	return 0;
}

// The bytes a pixel image takes from its address, skips included; 0 if it
// is not an image we read. Matches unpack_image's reads.
uint64 image_extent(const ClientAttribs &ca, int w, int h, uint32 format, uint32 type)
{
	const int n = format_components(format);
	const int size = type_size(type);
	if (n == 0 || size == 0 || type == GL_DOUBLE || w <= 0 || h <= 0)
		return 0;
	if (ca.unpack_skip_rows < 0 || ca.unpack_skip_pixels < 0)
		return 0;
	const int row_length = ca.unpack_row_length > 0 ? ca.unpack_row_length : w;
	const int group = n * size;
	const int align = ca.unpack_alignment;
	uint32 row_bytes = row_length * group;
	if (size < align)
		row_bytes = (row_bytes + align - 1) / align * align;
	return (uint64)ca.unpack_skip_rows * row_bytes + (uint64)ca.unpack_skip_pixels * group
		+ (uint64)(h - 1) * row_bytes + (uint64)w * group;
}

// A copy of size bytes of guest memory at addr, kept by the list: the
// address they have while it runs. 0 if they cannot be copied.
uint32 copy_guest(DisplayList &L, uint32 addr, uint64 size)
{
	if (size == 0 || size > COPY_LIMIT || L.blob.size() + size > BLOB_LIMIT || !in_ram(addr, (uint32)size))
		return 0;
	const uint32 at = (uint32)L.blob.size();
	const uint8 *src = Mac2HostAddr(addr);
	L.blob.insert(L.blob.end(), src, src + size);
	return BLOB_BASE + at;
}

// Keeps the array data of elements lo to hi (inclusive) of the enabled
// arrays, with the client state that says where they are
void snapshot_arrays(Context *c, DisplayList &L, Command &cmd, uint32 lo, uint32 hi)
{
	ClientAttribs s = c->ca;
	ArrayPtr *arrays[3 + MAX_UNITS] = {&s.vertex, &s.color, &s.texcoord[0], &s.texcoord[1], &s.normal};
	for (int k = 0; k < 3 + MAX_UNITS; k++) {
		ArrayPtr &p = *arrays[k];
		const uint32 size = type_size(p.type) * p.size;
		if (!p.on || size == 0)
			continue;
		const uint32 step = p.step();
		const uint64 span = (uint64)(hi - lo) * step + size;
		const uint32 at = copy_guest(L, p.ptr + lo * step, span);
		if (at)
			p.ptr = at - lo * step;		// Element i is at p.ptr + i * step, as before
	}
	cmd.snap = (int)L.snaps.size();
	L.snaps.push_back(s);
}

// Records one call of the list being made. Calls that read guest memory
// get copies of what they read.
void record(Context *c, int f, const Arg *a)
{
	DisplayList &L = *c->compiling;
	Command cmd;
	cmd.f = f;
	cmd.first = (uint32)L.args.size();
	cmd.snap = -1;
	for (int i = 0; i < nargs[f]; i++)
		L.args.push_back(a[i]);
	Arg *x = L.args.data() + cmd.first;	// Used before the next push_back only

	const Immediate &im = immediate[f];
	if (im.what != IM_NONE && im.what != IM_RASTERPOS && im.vector) {
		const int i = im.what == IM_MULTITEXCOORD ? 1 : 0;
		if (a[i].u)
			if (uint32 at = copy_guest(L, a[i].u, (uint64)im.count * type_size(im.type)))
				x[i].u = at;
	}

	switch (f) {
	case F_glLoadMatrixf: case F_glMultMatrixf:
		if (a[0].u)
			if (uint32 at = copy_guest(L, a[0].u, 64))
				x[0].u = at;
		break;
	case F_glLoadMatrixd: case F_glMultMatrixd:
		if (a[0].u)
			if (uint32 at = copy_guest(L, a[0].u, 128))
				x[0].u = at;
		break;
	case F_glTexParameterfv: case F_glTexParameteriv:
		if (a[2].u && a[1].u != GL_TEXTURE_BORDER_COLOR)
			if (uint32 at = copy_guest(L, a[2].u, 4))
				x[2].u = at;
		break;
	case F_glTexEnvfv: case F_glTexEnviv:
		if (a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, 16))
				x[2].u = at;
		break;
	case F_glTexGenfv: case F_glTexGeniv: case F_glTexGendv: {
		// As tex_gen reads them: one value for the mode, four for a plane
		const int n = a[1].u == GL_TEXTURE_GEN_MODE ? 1 : 4;
		if (a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, (uint64)n * (f == F_glTexGendv ? 8 : 4)))
				x[2].u = at;
		break;
	}
	case F_glClipPlane:
		if (a[1].u)
			if (uint32 at = copy_guest(L, a[1].u, 32))
				x[1].u = at;
		break;
	case F_glFogfv: case F_glFogiv:
		if (a[1].u)
			if (uint32 at = copy_guest(L, a[1].u, a[0].u == GL_FOG_COLOR ? 16 : 4))
				x[1].u = at;
		break;
	case F_glCallLists: {
		const int size = name_size(a[1].u);
		const int32 n = (int32)a[0].u;
		if (n > 0 && size > 0 && a[2].u)
			if (uint32 at = copy_guest(L, a[2].u, (uint64)n * size))
				x[2].u = at;
		break;
	}
	case F_glDrawElements: {
		const int32 count = (int32)a[1].u;
		const uint32 type = a[2].u;
		const int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
		if (count <= 0 || size == 0 || a[3].u == 0 || (uint64)count * size > COPY_LIMIT || !in_ram(a[3].u, count * size))
			break;
		const uint8 *p = Mac2HostAddr(a[3].u);
		uint32 lo = 0xffffffff, hi = 0;
		for (int i = 0; i < count; i++) {
			const uint32 index = size == 1 ? p[i] : size == 2 ? be16(p + 2 * i) : be32(p + 4 * i);
			if (index < lo) lo = index;
			if (index > hi) hi = index;
		}
		const uint32 at = copy_guest(L, a[3].u, (uint64)count * size);
		if (!at)
			break;
		x[3].u = at;
		if (hi - lo < 0x100000)
			snapshot_arrays(c, L, cmd, lo, hi);
		break;
	}
	case F_glDrawArrays: {
		const int32 first = (int32)a[1].u, count = (int32)a[2].u;
		if (count > 0 && first >= 0)
			snapshot_arrays(c, L, cmd, first, first + count - 1);
		break;
	}
	case F_glArrayElement: {
		const int32 i = (int32)a[0].u;
		if (i >= 0)
			snapshot_arrays(c, L, cmd, i, i);
		break;
	}
	case F_glTexImage2D: case F_glTexSubImage2D: {
		// Width and height are 3 and 4 for glTexImage2D, 4 and 5 for glTexSubImage2D
		const int w = (int32)a[f == F_glTexImage2D ? 3 : 4].u, h = (int32)a[f == F_glTexImage2D ? 4 : 5].u;
		if (a[8].u == 0)
			break;
		const uint64 extent = image_extent(c->ca, w, h, a[6].u, a[7].u);
		if (uint32 at = copy_guest(L, a[8].u, extent)) {
			x[8].u = at;
			cmd.snap = (int)L.snaps.size();
			L.snaps.push_back(c->ca);
		}
		break;
	}
	default:
		break;
	}
	L.cmds.push_back(cmd);
}


// --- Display lists: running ---

// Runs the calls of a list, with its copies in place of the guest memory
void run_list(Context *c, const DisplayList &L)
{
	if (c->list_depth >= MAX_LIST_DEPTH) {
		Note("display lists nested more than %d deep", MAX_LIST_DEPTH);
		return;
	}
	uint8 *const saved_data = blob_data;
	const uint32 saved_size = blob_size;
	const uint32 saved_mode = c->list_mode;
	blob_data = const_cast<uint8 *>(L.blob.data());
	blob_size = (uint32)L.blob.size();
	c->list_mode = 0;					// Running is not making
	c->list_depth++;
	for (size_t i = 0; i < L.cmds.size(); i++) {
		const Command &cmd = L.cmds[i];
		const Arg *a = L.args.data() + cmd.first;
		if (cmd.snap < 0) {
			ContextCall(c, cmd.f, a);
			continue;
		}
		// The client state the array calls took when the list was made. Locking
		// only keeps transformed positions, so it is off for these.
		const ClientAttribs saved_ca = c->ca;
		const int saved_lock = c->lock_count;
		c->ca = L.snaps[cmd.snap];
		c->lock_count = 0;
		ContextCall(c, cmd.f, a);
		c->ca = saved_ca;
		c->lock_count = saved_lock;
	}
	c->list_depth--;
	c->list_mode = saved_mode;
	blob_data = saved_data;
	blob_size = saved_size;
}

void call_list(Context *c, uint32 name)
{
	const std::map<uint32, std::shared_ptr<DisplayList> >::iterator it = c->shared->lists.find(name);
	if (it == c->shared->lists.end())
		return;
	const std::shared_ptr<DisplayList> keep = it->second;	// Kept whatever the list does to the table
	run_list(c, *keep);
}

void call_lists(Context *c, const Arg *a)
{
	const int32 n = (int32)a[0].u;
	const uint32 type = a[1].u, addr = a[2].u;
	const int size = name_size(type);
	if (size == 0) {
		set_error(c, GL_INVALID_ENUM);
		return;
	}
	if (n < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (n == 0)
		return;
	if ((uint64)n * size > COPY_LIMIT) {
		Note("glCallLists with %d names", n);
		return;
	}
	if (!readable(addr, n * size))
		return;
	// The names are read first: a list may change the memory they are in
	std::vector<uint32> names(n);
	const uint8 *p = host_addr(addr);
	for (int i = 0; i < n; i++) {
		const uint8 *q = p + i * size;
		uint32 v = 0;
		switch (type) {
		case GL_BYTE: v = (int8)q[0]; break;
		case GL_UNSIGNED_BYTE: v = q[0]; break;
		case GL_SHORT: v = (int16)be16(q); break;
		case GL_UNSIGNED_SHORT: v = be16(q); break;
		case GL_INT: case GL_UNSIGNED_INT: v = be32(q); break;
		case GL_FLOAT: v = (uint32)(int32)bef(q); break;
		case GL_2_BYTES: v = be16(q); break;
		case GL_3_BYTES: v = (uint32)q[0] << 16 | q[1] << 8 | q[2]; break;
		case GL_4_BYTES: v = be32(q); break;
		}
		names[i] = c->list_base + v;
	}
	for (int i = 0; i < n; i++)
		call_list(c, names[i]);
}

// glGenLists: range names not yet used, from next_list on
uint32 gen_lists(Context *c, int32 range)
{
	if (range < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (range == 0)
		return 0;
	Shared *s = c->shared;
	for (uint32 base = s->next_list, tries = 0; tries < 0x100000; base++, tries++) {
		bool unused = true;
		for (int32 k = 0; k < range && unused; k++)
			unused = !s->lists.count(base + k) && !s->reserved_lists.count(base + k);
		if (!unused)
			continue;
		for (int32 k = 0; k < range; k++)
			s->reserved_lists.insert(base + k);
		s->next_list = base + range;
		return base;
	}
	set_error(c, GL_OUT_OF_MEMORY);
	return 0;
}


// --- glReadPixels ---

void read_pixels(Context *c, const Arg *a)
{
	const int x = (int32)a[0].u, y = (int32)a[1].u, w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 format = a[4].u, type = a[5].u, dst = a[6].u;
	if (type != GL_UNSIGNED_BYTE || (format != GL_RGBA && format != GL_RGB && format != GL_BGRA_EXT)) {
		Missing("glReadPixels of this format or type");
		return;
	}
	if (!c->target || w <= 0 || h <= 0 || dst == 0)
		return;
	std::vector<uint32> pic(c->w * c->h);
	if (!rave_gpu::Finish(c->target, &pic[0]))
		return;
	const int n = format == GL_RGB ? 3 : 4;
	const int row_length = c->ca.pack_row_length > 0 ? c->ca.pack_row_length : w;
	const int align = c->ca.pack_alignment;
	const uint32 row_bytes = (row_length * n + align - 1) / align * align;
	const uint32 start = dst + c->ca.pack_skip_rows * row_bytes + c->ca.pack_skip_pixels * n;
	if (!readable(start, (h - 1) * row_bytes + w * n))
		return;
	uint8 *out = host_addr(start);
	for (int j = 0; j < h; j++) {
		const int gy = y + j;
		uint8 *p = out + j * row_bytes;
		for (int i = 0; i < w; i++, p += n) {
			const int gx = x + i;
			if (gx < 0 || gy < 0 || gx >= c->w || gy >= c->h)
				continue;
			const uint32 px = pic[(c->h - 1 - gy) * c->w + gx];
			const uint8 r = px >> 16, g = px >> 8, b = px, al = px >> 24;
			if (format == GL_BGRA_EXT) {
				p[0] = b; p[1] = g; p[2] = r; p[3] = al;
			} else {
				p[0] = r; p[1] = g; p[2] = b;
				if (n == 4)
					p[3] = al;
			}
		}
	}
}

// --- Raster position, glDrawPixels and glBitmap ---

// glRasterPos: the position through the matrices into window coordinates.
// It is valid only inside the clip volume; the colour is the current one.
void raster_pos(Context *c, const float *v)
{
	Vtx x;
	const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
	make_vtx(c, v, c->a.normal, c->a.color, cur, x);
	const float *q = x.c;
	const bool inside = q[3] > 0 && fabsf(q[0]) <= q[3] && fabsf(q[1]) <= q[3] && fabsf(q[2]) <= q[3];
	c->a.raster_valid = inside;
	if (!inside)
		return;
	WinV w;
	to_window(c, x, w);
	c->a.raster_pos[0] = w.x;
	c->a.raster_pos[1] = w.y;
	c->a.raster_pos[2] = w.z;
	// Lit, when lighting is on: the vertex's colour then comes from the light
	memcpy(c->a.raster_color, c->a.lit.lighting ? x.col : c->a.color, sizeof(c->a.raster_color));
}

// A rectangle of window pixels from (x0, y0) to (x1, y1), y up, at depth z,
// with the texture stretched over it: (0, 0) at (x0, y0), (1, 1) at (x1, y1).
// Each vertex has colour 'col' (r, g, b, a) and the colour scale 'kd'.
void draw_texture_rect(Context *c, const rave_gpu::State &s, float x0, float y0, float x1, float y1, float z,
	const float *col, const float *kd)
{
	const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
	const float us[4] = {0, 1, 1, 0}, vs[4] = {0, 0, 1, 1};
	rave_gpu::Vertex q[4];
	memset(q, 0, sizeof(q));
	for (int i = 0; i < 4; i++) {
		q[i].x = xs[i];
		q[i].y = c->h - ys[i];
		q[i].z = z;
		q[i].inv_w = 1;
		q[i].r = col[0]; q[i].g = col[1]; q[i].b = col[2]; q[i].a = col[3];
		q[i].u = us[i];
		q[i].v = vs[i];
		q[i].kr = kd[0]; q[i].kg = kd[1]; q[i].kb = kd[2];
	}
	const rave_gpu::Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
	rave_gpu::Draw(c->target, s, tri, 6);
}

// glDrawPixels: the image becomes a texture, drawn over its zoomed
// rectangle from the raster position with the guest's blending, depth and
// alpha tests. Nearest sampling gives the pixels back unchanged.
void draw_pixels(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const uint32 format = a[2].u, type = a[3].u, pixels = a[4].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	const int bytes = gl_pixels::raster_pixel_bytes(format, type);
	if (bytes == 0) {
		Missing("glDrawPixels of this format or type");
		Note("format 0x%x, type 0x%x", format, type);
		return;
	}
	if (!c->target || c->list_mode == GL_COMPILE || w == 0 || h == 0 || !c->a.raster_valid || pixels == 0)
		return;
	if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}

	const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
	const uint32 align = c->ca.unpack_alignment;
	const uint32 row_bytes = ((uint32)row_length * bytes + align - 1) / align * align;
	const uint32 start = pixels + c->ca.unpack_skip_rows * row_bytes + c->ca.unpack_skip_pixels * bytes;
	if (!readable(start, (h - 1) * row_bytes + w * bytes))
		return;

	const float zx = c->a.zoom[0], zy = c->a.zoom[1];
	if (zx == 0 || zy == 0)
		return;
	std::vector<uint32> &image = c->pixels;
	image.resize(w * h);
	gl_pixels::raster_unpack(Mac2HostAddr(start), w, h, row_bytes, format, type, c->ca.unpack_swap, &image[0]);

	void *tex = rave_gpu::TextureNew(w, h, &image[0]);
	if (!tex)
		return;
	rave_gpu::State s;
	Env env;
	if (make_state(c, s, env)) {
		// The guest's texture, if any, does not apply: the image is the texture, unmodulated.
		// The viewport does not clip pixels; the scissor box does.
		set_scissor(c, s, false);
		s.texture = tex;
		s.tex_op = 0;
		s.filter = false;
		s.sample = 0;
		s.max_level = 0;
		const float x0 = floorf(c->a.raster_pos[0] + 0.5f), y0 = floorf(c->a.raster_pos[1] + 0.5f);
		const float white4[4] = {1, 1, 1, 1}, white3[3] = {1, 1, 1};
		draw_texture_rect(c, s, x0, y0, x0 + w * zx, y0 + h * zy, c->a.raster_pos[2], white4, white3);
	}
	rave_gpu::TextureDelete(tex);
}

// glBitmap: the bits become a texture of white pixels that are opaque where
// a bit is set. Each fragment is the raster colour with the raster alpha,
// so the guest's blending applies as it does to any fragment. Where a bit
// is clear the shader discards it, and the guest's alpha test is decided
// once here, as the raster alpha is the same for every fragment. The raster
// position then moves by (xmove, ymove), whether or not it is valid.
void draw_bitmap(Context *c, const Arg *a)
{
	const int w = (int32)a[0].u, h = (int32)a[1].u;
	const float xorig = (float)a[2].d, yorig = (float)a[3].d, xmove = (float)a[4].d, ymove = (float)a[5].d;
	const uint32 bitmap = a[6].u;
	if (w < 0 || h < 0) {
		set_error(c, GL_INVALID_VALUE);
		return;
	}
	if (c->target && c->list_mode != GL_COMPILE && c->a.raster_valid && w > 0 && h > 0 && bitmap != 0) {
		if (c->ca.unpack_row_length < 0 || c->ca.unpack_skip_rows < 0 || c->ca.unpack_skip_pixels < 0) {
			set_error(c, GL_INVALID_VALUE);
			return;
		}
		const int row_length = c->ca.unpack_row_length > 0 ? c->ca.unpack_row_length : w;
		const uint32 align = c->ca.unpack_alignment;
		const uint32 row_bytes = ((row_length + 7) / 8 + align - 1) / align * align;
		const int skip = c->ca.unpack_skip_pixels;
		const uint32 start = bitmap + c->ca.unpack_skip_rows * row_bytes;
		if (readable(start, (h - 1) * row_bytes + (skip + w + 7) / 8)) {
			rave_gpu::State s;
			Env env;
			if (make_state(c, s, env)) {
				// The guest's alpha test, on the raster alpha, decides the whole bitmap
				const float ra = c->a.raster_color[3];
				bool pass = true;
				switch (s.alpha_func) {
				case 1: pass = ra < s.alpha_ref; break;
				case 2: pass = ra == s.alpha_ref; break;
				case 3: pass = ra <= s.alpha_ref; break;
				case 4: pass = ra > s.alpha_ref; break;
				case 5: pass = ra != s.alpha_ref; break;
				case 6: pass = ra >= s.alpha_ref; break;
				case 8: pass = false; break;
				}
				if (pass) {
					std::vector<uint8> cov(w * h);
					gl_pixels::bitmap_unpack(Mac2HostAddr(start), w, h, row_bytes, skip, c->ca.unpack_lsb, &cov[0]);
					std::vector<uint32> image(w * h);
					for (int i = 0; i < w * h; i++)
						image[i] = cov[i] ? 0xffffffffu : 0x00ffffffu;
					void *tex = rave_gpu::TextureNew(w, h, &image[0]);
					if (tex) {
						// Where a bit is clear the alpha is zero, and the shader discards it
						set_scissor(c, s, false);
						s.texture = tex;
						s.tex_op = 1;				// Modulated: white texels times the raster colour
						s.filter = false;
						s.sample = 0;
						s.max_level = 0;
						s.alpha_func = 4;			// Discard where the alpha is not above zero
						s.alpha_ref = 0;
						const float x0 = floorf(c->a.raster_pos[0] - xorig + 0.5f);
						const float y0 = floorf(c->a.raster_pos[1] - yorig + 0.5f);
						const float col[4] = {1, 1, 1, ra}, *kd = c->a.raster_color;
						draw_texture_rect(c, s, x0, y0, x0 + w, y0 + h, c->a.raster_pos[2], col, kd);
						rave_gpu::TextureDelete(tex);
					}
				}
			}
		}
	}
	c->a.raster_pos[0] += xmove;
	c->a.raster_pos[1] += ymove;
}

}	// namespace


/*
 *  Objects
 */

Shared *SharedNew()
{
	Shared *s = new Shared;
	s->textures[0] = Texture();
	return s;
}

void SharedDelete(Shared *s)
{
	if (s == NULL)
		return;
	for (std::map<uint32, Texture>::iterator i = s->textures.begin(); i != s->textures.end(); ++i)
		if (i->second.gpu)
			rave_gpu::TextureDelete(i->second.gpu);
	delete s;
}

Context *ContextNew(Shared *s, const Format &f)
{
	parse_immediate();
	Context *c = new Context;
	c->shared = s;
	c->format = f;
	for (size_t i = 0; i < sizeof(c->stacks) / sizeof(c->stacks[0]); i++)
		c->stacks[i].push_back(IDENTITY);
	c->a.draw_buffer = c->a.read_buffer = f.double_buffer ? GL_BACK : GL_FRONT;
	s->contexts.insert(c);
	return c;
}

void ContextDelete(Context *c)
{
	if (c == NULL)
		return;
	c->shared->contexts.erase(c);
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	delete c;
}

bool ContextSetSize(Context *c, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (w > 2048) w = 2048;
	if (h > 2048) h = 2048;
	if (!c->sized) {
		// The viewport and scissor box start as the first drawable's size
		c->a.viewport[2] = c->a.scissor_box[2] = w;
		c->a.viewport[3] = c->a.scissor_box[3] = h;
		c->sized = true;
	}
	if (c->target && c->w == w && c->h == h)
		return true;
	if (c->target)
		rave_gpu::TargetDelete(c->target);
	c->w = w;
	c->h = h;
	c->stencil_ok = false;
	c->target = rave_gpu::TargetNew(w, h, c->format.stencil != 0);
	if (!c->target) {
		Missing("drawing without a GPU");
		return false;
	}
	// The stencil bits are there only if the target could have them
	c->stencil_ok = c->format.stencil != 0 && rave_gpu::TargetHasStencil(c->target);
	// Black, as a new drawable is; alpha one where there is no alpha
	const float black[4] = {1, 0, 0, 0};
	rave_gpu::Clear(c->target, true, true, black);
	return true;
}

void ContextGetSize(const Context *c, int &w, int &h)
{
	w = c->w;
	h = c->h;
}

bool ContextDrawsToFront(const Context *c)
{
	return !c->format.double_buffer || c->a.draw_buffer == GL_FRONT || c->a.draw_buffer == GL_FRONT_AND_BACK
		|| c->a.draw_buffer == GL_FRONT_LEFT;
}

bool ContextRead(Context *c, uint32 *pixels)
{
	return c->target && rave_gpu::Finish(c->target, pixels);
}

bool ContextReadLater(Context *c)
{
	return c->target && rave_gpu::FinishLater(c->target);
}

const uint32 *ContextReadMap(Context *c)
{
	return c->target ? rave_gpu::FinishMap(c->target) : NULL;
}

void ContextReadUnmap(Context *c)
{
	if (c->target)
		rave_gpu::FinishUnmap(c->target);
}


/*
 *  A call
 */

uint32 ContextCall(Context *c, int f, const Arg *a)
{
	if (f < 0 || f >= F_COUNT)
		return 0;
	// A call made while a list is made is kept in it. Under GL_COMPILE it
	// does nothing else; under GL_COMPILE_AND_EXECUTE it goes on to run.
	if (c->list_mode && !not_listed(f) && f != F_glNewList) {
		record(c, f, a);
		if (c->list_mode == GL_COMPILE)
			return 0;
	}

	if (immediate[f].what != IM_NONE) {
		call_immediate(c, f, a);
		return 0;
	}

	Attribs &st = c->a;
	switch (f) {
	case F_glGetError: {
		const uint32 e = c->error;
		c->error = GL_NO_ERROR;
		return e;
	}
	case F_glGetIntegerv: case F_glGetBooleanv: case F_glGetFloatv: case F_glGetDoublev:
		get(c, f, a[0].u, a[1].u);
		return 0;
	case F_glGetPointerv: {
		uint32 p = 0;
		switch (a[0].u) {
		case GL_VERTEX_ARRAY_POINTER: p = c->ca.vertex.ptr; break;
		case GL_COLOR_ARRAY_POINTER: p = c->ca.color.ptr; break;
		case GL_TEXTURE_COORD_ARRAY_POINTER: p = c->ca.texcoord[c->ca.client_unit].ptr; break;
		case GL_NORMAL_ARRAY_POINTER: p = c->ca.normal.ptr; break;
		}
		if (a[1].u && readable(a[1].u, 4))
			WriteMacInt32(a[1].u, p);
		return 0;
	}

	// Begin and end
	case F_glBegin:
		if (a[0].u > GL_POLYGON) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		c->in_begin = true;
		c->prim_mode = a[0].u;
		c->prim.clear();
		return 0;
	case F_glEnd:
		if (!c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		c->in_begin = false;
		if (!c->prim.empty())
			draw_prims(c, c->prim_mode, &c->prim[0], (int)c->prim.size());
		return 0;
	case F_glEdgeFlag: case F_glEdgeFlagv:
		return 0;

	// Arrays
	case F_glVertexPointer: case F_glColorPointer: case F_glTexCoordPointer: {
		ArrayPtr &p = f == F_glVertexPointer ? c->ca.vertex : f == F_glColorPointer ? c->ca.color
			: c->ca.texcoord[c->ca.client_unit];
		p.size = (int32)a[0].u;
		p.type = a[1].u;
		p.stride = (int32)a[2].u;
		p.ptr = a[3].u;
		if (p.size < 1 || p.size > 4 || type_size(p.type) == 0)
			set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	case F_glNormalPointer:
		c->ca.normal.size = 3;
		c->ca.normal.type = a[0].u;
		c->ca.normal.stride = (int32)a[1].u;
		c->ca.normal.ptr = a[2].u;
		return 0;
	case F_glEnableClientState: case F_glDisableClientState: {
		ArrayPtr *p = client_array(c, a[0].u);
		if (p)
			p->on = f == F_glEnableClientState;
		if (f == F_glEnableClientState)
			st.enabled.insert(a[0].u);
		else
			st.enabled.erase(a[0].u);
		return 0;
	}
	case F_glArrayElement: {
		Vtx v;
		const bool ok = array_element(c, (int32)a[0].u, v, true);
		if (ok && c->in_begin)
			c->prim.push_back(v);
		return 0;
	}
	case F_glDrawArrays: {
		const int first = (int32)a[1].u, count = (int32)a[2].u;
		if (count <= 0 || first < 0)
			return 0;
		c->verts.resize(count);
		int n = 0;
		for (int i = 0; i < count; i++)
			if (array_element(c, first + i, c->verts[n], false))
				n++;
		draw_prims(c, a[0].u, &c->verts[0], n);
		return 0;
	}
	case F_glDrawElements: {
		const uint32 mode = a[0].u, type = a[2].u, indices = a[3].u;
		const int count = (int32)a[1].u;
		const int size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 0;
		if (size == 0) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		if (count <= 0 || !readable(indices, count * size))
			return 0;
		const uint8 *p = host_addr(indices);
		std::vector<uint32> &idx = c->indices;
		idx.resize(count);
		uint32 lo = 0xffffffff, hi = 0;
		for (int i = 0; i < count; i++) {
			const uint32 index = size == 1 ? p[i] : size == 2 ? be16(p + 2 * i) : be32(p + 4 * i);
			idx[i] = index;
			if (index < lo) lo = index;
			if (index > hi) hi = index;
		}
		if (hi - lo >= 0x100000) {
			Note("glDrawElements indices from %u to %u", lo, hi);
			return 0;
		}
		// Each vertex once, however often it is used
		std::vector<int> &slot = c->slots;
		slot.assign(hi - lo + 1, -1);
		c->verts.resize(count);
		int n = 0;
		for (int i = 0; i < count; i++) {
			int &s = slot[idx[i] - lo];
			if (s == -2)
				continue;			// Not there
			if (s >= 0) {
				c->verts[n++] = c->verts[s];
				continue;
			}
			if (array_element(c, (int)idx[i], c->verts[n], false))
				s = n++;
			else
				s = -2;
		}
		draw_prims(c, mode, &c->verts[0], n);
		return 0;
	}
	case F_glInterleavedArrays:
		Missing("glInterleavedArrays");
		return 0;
	case F_glLockArraysEXT: {
		const int first = (int32)a[0].u, count = (int32)a[1].u;
		if (first < 0 || count <= 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		c->lock_first = first;
		c->lock_count = count;
		c->lock_cache.resize(count);
		c->lock_serial.assign(count, 0);
		return 0;
	}
	case F_glUnlockArraysEXT:
		c->lock_count = 0;
		return 0;

	// Matrices
	case F_glMatrixMode:
		if (a[0].u >= GL_MODELVIEW && a[0].u <= GL_TEXTURE)
			c->matrix_mode = a[0].u - GL_MODELVIEW;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glLoadIdentity:
		current_matrix(c) = IDENTITY;
		matrix_changed(c);
		return 0;
	case F_glLoadMatrixf: case F_glLoadMatrixd: {
		Matrix m;
		if (read_matrix(a[0].u, f == F_glLoadMatrixd, m)) {
			current_matrix(c) = m;
			matrix_changed(c);
		}
		return 0;
	}
	case F_glMultMatrixf: case F_glMultMatrixd: {
		Matrix m;
		if (read_matrix(a[0].u, f == F_glMultMatrixd, m))
			mult_matrix(c, m);
		return 0;
	}
	case F_glPushMatrix: {
		std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
		if (s.size() >= STACK_DEPTH[c->matrix_mode])
			set_error(c, GL_STACK_OVERFLOW);
		else
			s.push_back(s.back());
		return 0;
	}
	case F_glPopMatrix: {
		std::vector<Matrix> &s = c->stacks[stack_index(c, c->matrix_mode)];
		if (s.size() <= 1)
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			s.pop_back();
			matrix_changed(c);
		}
		return 0;
	}
	case F_glTranslatef: case F_glTranslated: {
		Matrix m = IDENTITY;
		m.m[12] = (float)a[0].d; m.m[13] = (float)a[1].d; m.m[14] = (float)a[2].d;
		mult_matrix(c, m);
		return 0;
	}
	case F_glScalef: case F_glScaled: {
		Matrix m = IDENTITY;
		m.m[0] = (float)a[0].d; m.m[5] = (float)a[1].d; m.m[10] = (float)a[2].d;
		mult_matrix(c, m);
		return 0;
	}
	case F_glRotatef: case F_glRotated: {
		double x = a[1].d, y = a[2].d, z = a[3].d;
		const double len = sqrt(x * x + y * y + z * z);
		if (len == 0)
			return 0;
		x /= len; y /= len; z /= len;
		const double r = a[0].d * M_PI / 180, s = sin(r), co = cos(r), t = 1 - co;
		Matrix m = IDENTITY;
		m.m[0] = (float)(x * x * t + co);     m.m[4] = (float)(x * y * t - z * s); m.m[8] = (float)(x * z * t + y * s);
		m.m[1] = (float)(y * x * t + z * s); m.m[5] = (float)(y * y * t + co);     m.m[9] = (float)(y * z * t - x * s);
		m.m[2] = (float)(x * z * t - y * s); m.m[6] = (float)(y * z * t + x * s); m.m[10] = (float)(z * z * t + co);
		mult_matrix(c, m);
		return 0;
	}
	case F_glOrtho: case F_glFrustum: {
		const double l = a[0].d, r = a[1].d, b = a[2].d, t = a[3].d, n = a[4].d, fa = a[5].d;
		if (l == r || b == t || n == fa || (f == F_glFrustum && (n <= 0 || fa <= 0))) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		Matrix m = IDENTITY;
		if (f == F_glOrtho) {
			m.m[0] = (float)(2 / (r - l));
			m.m[5] = (float)(2 / (t - b));
			m.m[10] = (float)(-2 / (fa - n));
			m.m[12] = (float)(-(r + l) / (r - l));
			m.m[13] = (float)(-(t + b) / (t - b));
			m.m[14] = (float)(-(fa + n) / (fa - n));
		} else {
			m.m[0] = (float)(2 * n / (r - l));
			m.m[5] = (float)(2 * n / (t - b));
			m.m[8] = (float)((r + l) / (r - l));
			m.m[9] = (float)((t + b) / (t - b));
			m.m[10] = (float)(-(fa + n) / (fa - n));
			m.m[11] = -1;
			m.m[14] = (float)(-2 * fa * n / (fa - n));
			m.m[15] = 0;
		}
		mult_matrix(c, m);
		return 0;
	}

	// Where drawing goes
	case F_glViewport:
		if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (int i = 0; i < 4; i++)
			st.viewport[i] = (int32)a[i].u;
		if (st.viewport[2] > 2048) st.viewport[2] = 2048;
		if (st.viewport[3] > 2048) st.viewport[3] = 2048;
		return 0;
	case F_glDepthRange:
		st.depth_near = a[0].d < 0 ? 0 : a[0].d > 1 ? 1 : a[0].d;
		st.depth_far = a[1].d < 0 ? 0 : a[1].d > 1 ? 1 : a[1].d;
		return 0;
	case F_glScissor:
		if ((int32)a[2].u < 0 || (int32)a[3].u < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (int i = 0; i < 4; i++)
			st.scissor_box[i] = (int32)a[i].u;
		return 0;
	case F_glDrawBuffer:
		st.draw_buffer = a[0].u;
		return 0;
	case F_glReadBuffer:
		st.read_buffer = a[0].u;
		return 0;

	// User clip planes
	case F_glClipPlane: {
		const uint32 i = a[0].u - GL_CLIP_PLANE0;
		if (i >= 6) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		if (!readable(a[1].u, 32))
			return 0;
		const uint8 *src = host_addr(a[1].u);
		double eq[4];
		for (int k = 0; k < 4; k++)
			eq[k] = bed(src + 8 * k);
		// The equation is transformed by the inverse of the modelview matrix
		// now: p' = p M^-1. A singular M leaves it as given.
		Matrix minv;
		const bool ok = invert(c->stacks[0].back(), minv);
		for (int j = 0; j < 4; j++) {
			double s = 0;
			for (int k = 0; k < 4; k++)
				s += eq[k] * (ok ? minv.m[j * 4 + k] : (j == k ? 1 : 0));
			c->a.clip_plane[i][j] = (float)s;
		}
		return 0;
	}
	case F_glGetClipPlane: {
		const uint32 i = a[0].u - GL_CLIP_PLANE0;
		if (i >= 6) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		if (!readable(a[1].u, 32))
			return 0;
		for (int k = 0; k < 4; k++) {
			const double x = c->a.clip_plane[i][k];
			uint64 bits;
			memcpy(&bits, &x, 8);
			WriteMacInt32(a[1].u + 8 * k, (uint32)(bits >> 32));
			WriteMacInt32(a[1].u + 8 * k + 4, (uint32)bits);
		}
		return 0;
	}

	// Fragments
	case F_glEnable: case F_glDisable:
		set_enabled(c, a[0].u, f == F_glEnable);
		return 0;
	case F_glIsEnabled:
		return capability(c, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glDepthFunc:
		st.depth_func = a[0].u;
		return 0;
	case F_glDepthMask:
		st.depth_mask = (a[0].u & 0xff) != 0;
		return 0;
	case F_glStencilFunc: {
		const uint32 func = a[0].u;
		if (func < GL_NEVER || func > GL_ALWAYS) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		const int32 ref = (int32)a[1].u;
		st.stencil_func = func;
		st.stencil_ref = ref < 0 ? 0 : ref > 255 ? 255 : ref;
		st.stencil_value_mask = a[2].u;
		return 0;
	}
	case F_glStencilOp:
		if (stencil_op(a[0].u) < 0 || stencil_op(a[1].u) < 0 || stencil_op(a[2].u) < 0) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		st.stencil_fail = a[0].u;
		st.stencil_zfail = a[1].u;
		st.stencil_zpass = a[2].u;
		return 0;
	case F_glStencilMask:
		st.stencil_writemask = a[0].u;
		return 0;
	case F_glBlendFunc:
		st.blend_src = a[0].u;
		st.blend_dst = a[1].u;
		return 0;
	case F_glAlphaFunc:
		st.alpha_func = a[0].u;
		st.alpha_ref = (float)a[1].d;
		return 0;
	case F_glFogf: case F_glFogi:
		set_fog(c, a[0].u, f == F_glFogf ? (float)a[1].d : (float)(int32)a[1].u,
			f == F_glFogf ? (uint32)(int32)a[1].d : a[1].u);
		return 0;
	case F_glFogfv: case F_glFogiv: {
		// Colours and the other values come through a pointer
		const uint32 pname = a[0].u;
		const bool colour = pname == GL_FOG_COLOR;
		const int n = colour ? 4 : 1;
		if (a[1].u == 0 || !readable(a[1].u, 4 * n))
			return 0;
		const uint8 *p = host_addr(a[1].u);
		const uint32 type = f == F_glFogfv ? GL_FLOAT : GL_INT;
		float v[4];
		for (int i = 0; i < n; i++)
			v[i] = read_value(p + 4 * i, type, colour);
		if (colour) {
			for (int i = 0; i < 4; i++)
				st.fog_color[i] = clamp01(v[i]);
		} else
			set_fog(c, pname, v[0], (uint32)(int32)v[0]);
		return 0;
	}
	case F_glColorMask:
		for (int i = 0; i < 4; i++)
			st.color_mask[i] = (a[i].u & 0xff) != 0;
		return 0;
	case F_glCullFace:
		st.cull_mode = a[0].u;
		return 0;
	case F_glFrontFace:
		st.front_face = a[0].u;
		return 0;
	case F_glShadeModel:
		st.shade_model = a[0].u;
		return 0;
	case F_glPolygonMode:
		if (a[0].u == GL_FRONT || a[0].u == GL_FRONT_AND_BACK)
			st.polygon_mode[0] = a[1].u;
		if (a[0].u == GL_BACK || a[0].u == GL_FRONT_AND_BACK)
			st.polygon_mode[1] = a[1].u;
		return 0;
	case F_glPolygonOffset:
		st.offset_factor = (float)a[0].d;
		st.offset_units = (float)a[1].d;
		return 0;
	case F_glLineWidth:
		st.line_width = (float)a[0].d;
		return 0;
	case F_glPointSize:
		st.point_size = (float)a[0].d;
		return 0;
	case F_glHint: case F_glFlush: case F_glFinish:
		return 0;

	// Clearing
	case F_glClearColor:
		for (int i = 0; i < 4; i++)
			st.clear_color[i] = (float)a[i].d;
		return 0;
	case F_glClearDepth:
		st.clear_depth = a[0].d;
		return 0;
	case F_glClearStencil:
		st.clear_stencil = (int32)a[0].u;
		return 0;
	case F_glClearAccum: case F_glClearIndex:
		return 0;
	case F_glClear:
		clear(c, a[0].u);
		return 0;

	// Textures
	case F_glGenTextures: {
		const int n = (int32)a[0].u;
		if (n < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		if (a[1].u == 0 || !readable(a[1].u, n * 4))
			return 0;
		for (int i = 0; i < n; i++) {
			while (c->shared->textures.count(c->shared->next_texture))
				c->shared->next_texture++;
			WriteMacInt32(a[1].u + 4 * i, c->shared->next_texture++);
		}
		return 0;
	}
	case F_glDeleteTextures: {
		const int n = (int32)a[0].u;
		if (n <= 0 || a[1].u == 0 || !readable(a[1].u, n * 4))
			return 0;
		for (int i = 0; i < n; i++)
			delete_texture(c, ReadMacInt32(a[1].u + 4 * i));
		return 0;
	}
	case F_glBindTexture:
		if (a[0].u == GL_TEXTURE_2D) {
			st.tu[c->active_unit].bound_2d = a[1].u;
			c->shared->textures[a[1].u];		// Made at its first binding
		} else if (a[0].u != GL_TEXTURE_1D)
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glIsTexture:
		return a[0].u && find_texture(c, a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glAreTexturesResident: {
		const int n = (int32)a[0].u;
		if (n > 0 && a[2].u && readable(a[2].u, n))
			for (int i = 0; i < n; i++)
				WriteMacInt8(a[2].u + i, GL_TRUE);
		return GL_TRUE;
	}
	case F_glPrioritizeTextures:
		return 0;
	case F_glTexImage2D:
		tex_image(c, a);
		return 0;
	case F_glTexSubImage2D:
		tex_sub_image(c, a);
		return 0;
	case F_glTexImage1D: case F_glTexSubImage1D:
		Missing("1D textures");
		return 0;
	case F_glCopyTexImage1D: case F_glCopyTexImage2D: case F_glCopyTexSubImage1D: case F_glCopyTexSubImage2D:
		Missing("copying to textures");
		return 0;
	case F_glTexParameterf: case F_glTexParameteri:
		tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterf ? (float)a[2].d : (float)(int32)a[2].u);
		return 0;
	case F_glTexParameterfv: case F_glTexParameteriv:
		if (a[1].u == GL_TEXTURE_BORDER_COLOR || a[2].u == 0 || !readable(a[2].u, 4))
			return 0;
		tex_parameter(c, a[0].u, a[1].u, f == F_glTexParameterfv ? bef(host_addr(a[2].u)) : (float)(int32)ReadMacInt32(a[2].u));
		return 0;
	case F_glGetTexParameterfv: case F_glGetTexParameteriv: {
		const Texture &t = bound_texture(c);
		float v;
		switch (a[1].u) {
		case GL_TEXTURE_MIN_FILTER: v = t.min_filter; break;
		case GL_TEXTURE_MAG_FILTER: v = t.mag_filter; break;
		case GL_TEXTURE_WRAP_S: v = t.wrap_s; break;
		case GL_TEXTURE_WRAP_T: v = t.wrap_t; break;
		case GL_TEXTURE_PRIORITY: v = t.priority; break;
		case GL_TEXTURE_RESIDENT: v = 1; break;
		default: set_error(c, GL_INVALID_ENUM); return 0;
		}
		if (a[2].u && readable(a[2].u, 4)) {
			if (f == F_glGetTexParameterfv)
				write_float(a[2].u, v);
			else
				WriteMacInt32(a[2].u, (int32)v);
		}
		return 0;
	}
	case F_glGetTexLevelParameterfv: case F_glGetTexLevelParameteriv: {
		const Texture &t = bound_texture(c);
		const int level = (int32)a[1].u;
		int32 v = 0;
		const bool defined = a[0].u == GL_TEXTURE_2D && level >= 0 && level < 32 && (t.defined & (1u << level));
		switch (a[2].u) {
		case GL_TEXTURE_WIDTH: v = defined ? (t.w >> level ? t.w >> level : 1) : 0; break;
		case GL_TEXTURE_HEIGHT: v = defined ? (t.h >> level ? t.h >> level : 1) : 0; break;
		case GL_TEXTURE_INTERNAL_FORMAT: v = defined ? t.internal : 1; break;
		case GL_TEXTURE_BORDER: v = 0; break;
		default: set_error(c, GL_INVALID_ENUM); return 0;
		}
		if (a[0].u == GL_PROXY_TEXTURE_2D)
			Missing("proxy textures");
		if (a[3].u && readable(a[3].u, 4)) {
			if (f == F_glGetTexLevelParameterfv)
				write_float(a[3].u, (float)v);
			else
				WriteMacInt32(a[3].u, v);
		}
		return 0;
	}
	case F_glTexGend: case F_glTexGendv: case F_glTexGenf: case F_glTexGenfv: case F_glTexGeni: case F_glTexGeniv:
		tex_gen(c, f, a);
		return 0;
	case F_glGetTexGendv: case F_glGetTexGenfv: case F_glGetTexGeniv:
		tex_gen_get(c, f, a);
		return 0;
	case F_glTexEnvf: case F_glTexEnvi:
		if (a[0].u == GL_TEXTURE_ENV && a[1].u == GL_TEXTURE_ENV_MODE)
			st.tu[c->active_unit].env_mode = f == F_glTexEnvf ? (uint32)a[2].d : a[2].u;
		return 0;
	case F_glTexEnvfv: case F_glTexEnviv: {
		if (a[0].u != GL_TEXTURE_ENV || a[2].u == 0 || !readable(a[2].u, 16))
			return 0;
		const uint8 *p = host_addr(a[2].u);
		TexUnit &unit = st.tu[c->active_unit];
		if (a[1].u == GL_TEXTURE_ENV_MODE)
			unit.env_mode = f == F_glTexEnvfv ? (uint32)bef(p) : be32(p);
		else if (a[1].u == GL_TEXTURE_ENV_COLOR)
			for (int i = 0; i < 4; i++)
				unit.env_color[i] = f == F_glTexEnvfv ? bef(p + 4 * i) : (float)((int32)be32(p + 4 * i) / 2147483647.0);
		return 0;
	}
	case F_glGetTexEnvfv: case F_glGetTexEnviv:
		if (a[1].u == GL_TEXTURE_ENV_MODE && a[2].u && readable(a[2].u, 4)) {
			if (f == F_glGetTexEnvfv)
				write_float(a[2].u, (float)st.tu[c->active_unit].env_mode);
			else
				WriteMacInt32(a[2].u, st.tu[c->active_unit].env_mode);
		}
		return 0;
	case F_glPixelStorei: case F_glPixelStoref: {
		const int32 v = f == F_glPixelStorei ? (int32)a[1].u : (int32)a[1].d;
		ClientAttribs &ca = c->ca;
		switch (a[0].u) {
		case GL_UNPACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.unpack_alignment = v; break;
		case GL_UNPACK_ROW_LENGTH: ca.unpack_row_length = v; break;
		case GL_UNPACK_SKIP_ROWS: ca.unpack_skip_rows = v; break;
		case GL_UNPACK_SKIP_PIXELS: ca.unpack_skip_pixels = v; break;
		case GL_UNPACK_SWAP_BYTES: ca.unpack_swap = v != 0; break;
		case GL_UNPACK_LSB_FIRST: ca.unpack_lsb = v != 0; break;
		case GL_PACK_ALIGNMENT: if (v == 1 || v == 2 || v == 4 || v == 8) ca.pack_alignment = v; break;
		case GL_PACK_ROW_LENGTH: ca.pack_row_length = v; break;
		case GL_PACK_SKIP_ROWS: ca.pack_skip_rows = v; break;
		case GL_PACK_SKIP_PIXELS: ca.pack_skip_pixels = v; break;
		case GL_PACK_SWAP_BYTES: ca.pack_swap = v != 0; break;
		case GL_PACK_LSB_FIRST: ca.pack_lsb = v != 0; break;
		}
		return 0;
	}
	case F_glActiveTextureARB:
		if (a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available())
			c->active_unit = a[0].u - GL_TEXTURE0_ARB;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;
	case F_glClientActiveTextureARB:
		if (a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available())
			c->ca.client_unit = a[0].u - GL_TEXTURE0_ARB;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;

	// Rectangles
	case F_glRectf: case F_glRectd: case F_glRecti: case F_glRects: {
		const bool fl = f == F_glRectf || f == F_glRectd;
		float r[4];
		for (int i = 0; i < 4; i++)
			r[i] = fl ? (float)a[i].d : (float)(f == F_glRects ? (int16)a[i].u : (int32)a[i].u);
		Vtx v[4];
		const float xs[4] = {r[0], r[2], r[2], r[0]}, ys[4] = {r[1], r[1], r[3], r[3]};
		const float *cur[MAX_UNITS] = {st.tu[0].texcoord, st.tu[1].texcoord};
		for (int i = 0; i < 4; i++) {
			const float pos[4] = {xs[i], ys[i], 0, 1};
			make_vtx(c, pos, st.normal, st.color, cur, v[i]);
		}
		draw_prims(c, GL_POLYGON, v, 4);
		return 0;
	}

	// Saving state
	case F_glPushAttrib:
		if (c->attrib_stack.size() >= ATTRIB_DEPTH)
			set_error(c, GL_STACK_OVERFLOW);
		else
			c->attrib_stack.push_back(st);
		Missing("glPushAttrib (all state comes back, whatever the mask)");
		return 0;
	case F_glPopAttrib:
		if (c->attrib_stack.empty())
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			st = c->attrib_stack.back();
			c->attrib_stack.pop_back();
		}
		return 0;
	case F_glPushClientAttrib:
		if (c->client_attrib_stack.size() >= ATTRIB_DEPTH)
			set_error(c, GL_STACK_OVERFLOW);
		else
			c->client_attrib_stack.push_back(c->ca);
		return 0;
	case F_glPopClientAttrib:
		if (c->client_attrib_stack.empty())
			set_error(c, GL_STACK_UNDERFLOW);
		else {
			c->ca = c->client_attrib_stack.back();
			c->client_attrib_stack.pop_back();
		}
		return 0;

	// Display lists
	case F_glGenLists:
		return gen_lists(c, (int32)a[0].u);
	case F_glNewList: {
		if (c->list_mode || c->in_begin) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		if (a[0].u == 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		if (a[1].u != GL_COMPILE && a[1].u != GL_COMPILE_AND_EXECUTE) {
			set_error(c, GL_INVALID_ENUM);
			return 0;
		}
		// A list being made is in the table at once, and so is a list it
		// replaces: the old one stays for the calls still running it
		c->compiling = std::make_shared<DisplayList>();
		c->shared->lists[a[0].u] = c->compiling;
		c->list_mode = a[1].u;
		return 0;
	}
	case F_glEndList:
		if (!c->list_mode) {
			set_error(c, GL_INVALID_OPERATION);
			return 0;
		}
		c->list_mode = 0;
		c->compiling.reset();
		return 0;
	case F_glCallList:
		call_list(c, a[0].u);
		return 0;
	case F_glCallLists:
		call_lists(c, a);
		return 0;
	case F_glIsList:
		return c->shared->lists.count(a[0].u) ? GL_TRUE : GL_FALSE;
	case F_glDeleteLists: {
		const int32 range = (int32)a[1].u;
		if (range < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		for (int32 k = 0; k < range; k++) {
			c->shared->lists.erase(a[0].u + k);
			c->shared->reserved_lists.erase(a[0].u + k);
		}
		return 0;
	}
	case F_glListBase:
		c->list_base = a[0].u;
		return 0;

	case F_glReadPixels:
		read_pixels(c, a);
		return 0;
	case F_glDrawPixels:
		draw_pixels(c, a);
		return 0;
	case F_glBitmap:
		draw_bitmap(c, a);
		return 0;
	case F_glPixelZoom:
		st.zoom[0] = (float)a[0].d;
		st.zoom[1] = (float)a[1].d;
		return 0;
	case F_glCopyPixels:
		Missing("glCopyPixels");
		return 0;

	// Lighting
	case F_glLightf: case F_glLighti: {
		const float v = f == F_glLightf ? (float)a[2].d : (float)(int32)a[2].u;
		light_param(c, a[0].u, a[1].u, &v, 1);
		return 0;
	}
	case F_glLightfv: case F_glLightiv: {
		const uint32 pname = a[1].u;
		const int n = light_count(pname);
		float v[4];
		if (n == 0)
			set_error(c, GL_INVALID_ENUM);
		else if (read_params(c, a[2].u, n, f == F_glLightiv,
				pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR, v))
			light_param(c, a[0].u, pname, v, n);
		return 0;
	}
	case F_glLightModelf: case F_glLightModeli: {
		const float v = f == F_glLightModelf ? (float)a[1].d : (float)(int32)a[1].u;
		light_model_param(c, a[0].u, &v, 1);
		return 0;
	}
	case F_glLightModelfv: case F_glLightModeliv: {
		const uint32 pname = a[0].u;
		const int n = pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1;
		float v[4];
		if (pname != GL_LIGHT_MODEL_AMBIENT && pname != GL_LIGHT_MODEL_LOCAL_VIEWER && pname != GL_LIGHT_MODEL_TWO_SIDE)
			set_error(c, GL_INVALID_ENUM);
		else if (read_params(c, a[1].u, n, f == F_glLightModeliv, n == 4, v))
			light_model_param(c, pname, v, n);
		return 0;
	}
	case F_glMaterialf: case F_glMateriali: {
		const float v = f == F_glMaterialf ? (float)a[2].d : (float)(int32)a[2].u;
		material_param(c, a[0].u, a[1].u, &v, 1);
		return 0;
	}
	case F_glMaterialfv: case F_glMaterialiv: {
		const uint32 pname = a[1].u;
		const int n = material_count(pname);
		float v[4];
		if (n == 0)
			set_error(c, GL_INVALID_ENUM);
		else if (read_params(c, a[2].u, n, f == F_glMaterialiv, n == 4, v))
			material_param(c, a[0].u, pname, v, n);
		return 0;
	}
	case F_glColorMaterial:
		color_material(c, a[0].u, a[1].u);
		return 0;

	// Accepted and not acted on: their features say so when enabled
	case F_glLineStipple: case F_glPolygonStipple: case F_glLogicOp: case F_glIndexMask:
	case F_glPixelTransferf: case F_glPixelTransferi:
	case F_glPixelMapfv: case F_glPixelMapuiv: case F_glPixelMapusv:
	case F_glBlendColorEXT: case F_glBlendEquationEXT:
		return 0;
	}

	Missing(names[f]);
	return 0;
}

}	// namespace gl
