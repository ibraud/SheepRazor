/*
 *  gl_check.cpp - What is wrong with a call's arguments, before the call is made
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  A call with a check here goes through it first (ContextCall), and a
 *  call that fails sets the error and does nothing else. The errors are
 *  the ones Apple's OpenGL 1.2.4 gave for the same arguments, with its
 *  software renderer in Mac OS 9.2.2 (tools/gl/mkgloracle.py,
 *  tests/opengl/oracle_apple.txt). Where that is not what the OpenGL 1.1
 *  specification says, the comment says so.
 *
 *  Also here: which calls may be made between glBegin and glEnd.
 */

#include "gl_calls.h"
#include "gl_guest.h"

namespace gl {

namespace {

const uint32 E = GL_INVALID_ENUM, V = GL_INVALID_VALUE, O = GL_INVALID_OPERATION;

inline bool compare_func(uint32 f) { return f >= GL_NEVER && f <= GL_ALWAYS; }
inline bool face(uint32 f) { return f == GL_FRONT || f == GL_BACK || f == GL_FRONT_AND_BACK; }

// One value of a glSomethingv call's array: a float, or an integer as it is
bool value_at(uint32 addr, bool is_float, double &v)
{
	if (addr == 0 || !readable(addr, 4))
		return false;
	const uint8 *p = host_addr(addr);
	v = is_float ? (double)bef(p) : (double)(int32)be32(p);
	return true;
}

uint32 check_Enable(Context *, int, const Arg *a)
{
	return valid_capability(a[0].u) ? 0 : E;
}

inline bool client_array(uint32 cap)
{
	return cap == GL_VERTEX_ARRAY || cap == GL_NORMAL_ARRAY || cap == GL_COLOR_ARRAY || cap == GL_INDEX_ARRAY
		|| cap == GL_TEXTURE_COORD_ARRAY || cap == GL_EDGE_FLAG_ARRAY
		|| cap == GL_SECONDARY_COLOR_ARRAY_EXT;		// EXT_secondary_color's, which Apple's refuses
}

uint32 check_IsEnabled(Context *, int, const Arg *a)
{
	return valid_capability(a[0].u) || client_array(a[0].u) ? 0 : E;
}

uint32 check_ClientState(Context *, int, const Arg *a)
{
	return client_array(a[0].u) ? 0 : E;
}

// Every factor is taken as the source's and as the destination's: those of
// table 4.1 and table 4.2, the four constant ones of EXT_blend_color, and
// each side's in the other's place, as OpenGL 1.4 and later have it (1.2.1
// keeps GL_SRC_COLOR from the source and GL_DST_COLOR and
// GL_SRC_ALPHA_SATURATE from the destination; the GPU draws them all).
// Apple's software renderer refused the constant ones.
inline bool blend_factor(uint32 f)
{
	return f == GL_ZERO || f == GL_ONE || (f >= GL_SRC_COLOR && f <= GL_SRC_ALPHA_SATURATE)
		|| (f >= GL_CONSTANT_COLOR_EXT && f <= GL_ONE_MINUS_CONSTANT_ALPHA_EXT);
}

uint32 check_BlendFunc(Context *, int, const Arg *a)
{
	return blend_factor(a[0].u) && blend_factor(a[1].u) ? 0 : E;
}

uint32 check_CompareFunc(Context *, int, const Arg *a)
{
	return compare_func(a[0].u) ? 0 : E;
}

uint32 check_CullFace(Context *, int, const Arg *a)
{
	return face(a[0].u) ? 0 : E;
}

uint32 check_FrontFace(Context *, int, const Arg *a)
{
	return a[0].u == GL_CW || a[0].u == GL_CCW ? 0 : E;
}

uint32 check_ShadeModel(Context *, int, const Arg *a)
{
	return a[0].u == GL_FLAT || a[0].u == GL_SMOOTH ? 0 : E;
}

uint32 check_PolygonMode(Context *, int, const Arg *a)
{
	return face(a[0].u) && a[1].u >= GL_POINT && a[1].u <= GL_FILL ? 0 : E;
}

uint32 check_MatrixMode(Context *, int, const Arg *a)
{
	return (a[0].u >= GL_MODELVIEW && a[0].u <= GL_TEXTURE) || a[0].u == gl_imaging::MATRIX_MODE_COLOR ? 0 : E;
}

// There are no right buffers. A buffer that is not a name at all is
// GL_INVALID_ENUM, one the drawable lacks GL_INVALID_OPERATION (4.2.1,
// 4.3.2). glReadBuffer takes neither GL_NONE nor GL_FRONT_AND_BACK,
// which name no one buffer.
uint32 check_Buffer(Context *c, int f, const Arg *a)
{
	const uint32 b = a[0].u;
	if (f == F_glReadBuffer && (b == GL_FRONT_AND_BACK || b == GL_NONE))
		return E;
	if (b >= GL_AUX0 && b < GL_AUX0 + 4)		// The four names Apple's has
		return b < GL_AUX0 + AUX_BUFFERS ? 0 : O;
	if (b != GL_NONE && (b < GL_FRONT_LEFT || b > GL_FRONT_AND_BACK))
		return E;
	if (b == GL_RIGHT || b == GL_FRONT_RIGHT || b == GL_BACK_RIGHT)
		return O;
	if (!c->format.double_buffer && (b == GL_BACK || b == GL_BACK_LEFT))
		return O;
	return 0;
}

uint32 check_Hint(Context *, int, const Arg *a)
{
	const uint32 t = a[0].u, m = a[1].u;
	if (!(t >= GL_PERSPECTIVE_CORRECTION_HINT && t <= GL_FOG_HINT) && t != GL_TRANSFORM_HINT_APPLE
			&& t != GL_CLIP_VOLUME_CLIPPING_HINT_EXT && t != GL_TEXTURE_COMPRESSION_HINT_ARB)
		return E;
	return m == GL_DONT_CARE || m == GL_FASTEST || m == GL_NICEST ? 0 : E;
}

// A negative density is refused (3.10); the start and the end may be anything
uint32 check_Fog(Context *, int f, const Arg *a)
{
	const uint32 pname = a[0].u;
	const bool vector = f == F_glFogfv || f == F_glFogiv, is_float = f == F_glFogf || f == F_glFogfv;
	if (pname < GL_FOG_INDEX || pname > GL_FOG_COLOR || (pname == GL_FOG_COLOR && !vector))
		return E;
	if (pname == GL_FOG_COLOR)
		return 0;
	double v;
	if (!vector)
		v = is_float ? a[1].d : (double)(int32)a[1].u;
	else if (!value_at(a[1].u, is_float, v))
		return 0;
	if (pname == GL_FOG_MODE)
		return v == GL_LINEAR || v == GL_EXP || v == GL_EXP2 ? 0 : E;
	return pname == GL_FOG_DENSITY && v < 0 ? V : 0;
}

uint32 check_Width(Context *, int, const Arg *a)
{
	return a[0].d > 0 ? 0 : V;
}

uint32 check_Clear(Context *, int, const Arg *a)
{
	return a[0].u & ~0x4700u ? V : 0;
}

uint32 check_LogicOp(Context *, int, const Arg *a)
{
	return a[0].u >= GL_CLEAR && a[0].u <= GL_SET ? 0 : E;
}

uint32 check_StencilOp(Context *, int, const Arg *a)
{
	for (int i = 0; i < 3; i++)
		if (stencil_op(a[i].u) < 0)
			return E;
	return 0;
}

// A float is rounded to the nearest integer where a whole number is
// needed (3.6.1), and the four flags are on for anything but zero
uint32 check_PixelStore(Context *, int f, const Arg *a)
{
	const uint32 pname = a[0].u;
	const double v = f == F_glPixelStoref ? floor(a[1].d + 0.5) : (double)(int32)a[1].u;
	// OpenGL 1.2's four for 3D images (3.6.1), none of them negative
	if (pname >= GL_PACK_SKIP_IMAGES && pname <= GL_UNPACK_IMAGE_HEIGHT)
		return v < 0 ? V : 0;
	if (!(pname >= GL_UNPACK_SWAP_BYTES && pname <= GL_UNPACK_ALIGNMENT)
			&& !(pname >= GL_PACK_SWAP_BYTES && pname <= GL_PACK_ALIGNMENT))
		return E;
	if (pname == GL_UNPACK_ALIGNMENT || pname == GL_PACK_ALIGNMENT)
		return v == 1 || v == 2 || v == 4 || v == 8 ? 0 : V;
	if (pname == GL_UNPACK_SWAP_BYTES || pname == GL_UNPACK_LSB_FIRST || pname == GL_PACK_SWAP_BYTES
			|| pname == GL_PACK_LSB_FIRST)
		return 0;
	return v < 0 ? V : 0;
}

uint32 check_PixelTransfer(Context *, int, const Arg *a)
{
	const uint32 pname = a[0].u;
	// The imaging subset's: the scales and biases after convolution and after the colour matrix
	if ((pname >= gl_imaging::POST_CONVOLUTION_RED_SCALE && pname <= gl_imaging::POST_CONVOLUTION_ALPHA_BIAS)
			|| (pname >= gl_imaging::POST_COLOR_MATRIX_RED_SCALE && pname <= gl_imaging::POST_COLOR_MATRIX_ALPHA_BIAS))
		return 0;
	return pname >= GL_MAP_COLOR && pname <= GL_DEPTH_BIAS && pname != GL_ZOOM_X && pname != GL_ZOOM_Y ? 0 : E;
}

// A table's size is from 1 to GL_MAX_PIXEL_MAP_TABLE, and a power of two
// for the tables an index looks up
uint32 check_PixelMap(Context *, int, const Arg *a)
{
	const uint32 map = a[0].u;
	const int32 n = (int32)a[1].u;
	if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A)
		return E;
	if (n < 1 || n > MAX_PIXEL_MAP)
		return V;
	return map <= GL_PIXEL_MAP_I_TO_A && (n & (n - 1)) ? V : 0;
}

uint32 check_GetPixelMap(Context *, int, const Arg *a)
{
	return a[0].u >= GL_PIXEL_MAP_I_TO_I && a[0].u <= GL_PIXEL_MAP_A_TO_A ? 0 : E;
}

uint32 check_BlendEquationEXT(Context *, int, const Arg *a)
{
	const uint32 m = a[0].u;
	return m == GL_FUNC_ADD_EXT || m == GL_MIN_EXT || m == GL_MAX_EXT || m == GL_FUNC_SUBTRACT_EXT
		|| m == GL_FUNC_REVERSE_SUBTRACT_EXT || m == GL_LOGIC_OP ? 0 : E;
}

uint32 check_LightModel(Context *, int f, const Arg *a)
{
	const uint32 pname = a[0].u;
	const bool vector = f == F_glLightModelfv || f == F_glLightModeliv;
	if (pname == GL_LIGHT_MODEL_AMBIENT)
		return vector ? 0 : E;
	// OpenGL 1.2's (2.13.1), which Apple's refuses: one of two names
	if (pname == GL_LIGHT_MODEL_COLOR_CONTROL) {
		const bool is_float = f == F_glLightModelf || f == F_glLightModelfv;
		double v;
		if (!vector)
			v = is_float ? a[1].d : (double)(int32)a[1].u;
		else if (!value_at(a[1].u, is_float, v))
			return 0;
		return v == GL_SINGLE_COLOR || v == GL_SEPARATE_SPECULAR_COLOR ? 0 : E;
	}
	return pname == GL_LIGHT_MODEL_LOCAL_VIEWER || pname == GL_LIGHT_MODEL_TWO_SIDE
		|| pname == GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE ? 0 : E;
}

uint32 check_ColorMaterial(Context *, int, const Arg *a)
{
	const uint32 m = a[1].u;
	return face(a[0].u) && (m == GL_EMISSION || m == GL_AMBIENT || m == GL_DIFFUSE || m == GL_SPECULAR
		|| m == GL_AMBIENT_AND_DIFFUSE) ? 0 : E;
}

uint32 check_Light(Context *, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const bool vector = f == F_glLightfv || f == F_glLightiv, is_float = f == F_glLightf || f == F_glLightfv;
	if (a[0].u < GL_LIGHT0 || a[0].u >= GL_LIGHT0 + (uint32)light::LIGHTS)
		return E;
	const bool scalar_name = pname >= GL_SPOT_EXPONENT && pname <= GL_QUADRATIC_ATTENUATION;
	const bool vector_name = (pname >= GL_AMBIENT && pname <= GL_POSITION) || pname == GL_SPOT_DIRECTION;
	if (!scalar_name && !(vector && vector_name))
		return E;
	if (!scalar_name)
		return 0;
	double v;
	if (!vector)
		v = is_float ? a[2].d : (double)(int32)a[2].u;
	else if (!value_at(a[2].u, is_float, v))
		return 0;
	if (pname == GL_SPOT_CUTOFF)
		return (v >= 0 && v <= 90) || v == 180 ? 0 : V;
	return v < 0 || (pname == GL_SPOT_EXPONENT && v > 128) ? V : 0;
}

uint32 check_Material(Context *, int f, const Arg *a)
{
	const uint32 pname = a[1].u;
	const bool vector = f == F_glMaterialfv || f == F_glMaterialiv, is_float = f == F_glMaterialf || f == F_glMaterialfv;
	if (!face(a[0].u))
		return E;
	if (pname != GL_SHININESS)
		return vector && (pname == GL_EMISSION || (pname >= GL_AMBIENT && pname <= GL_SPECULAR)
			|| pname == GL_AMBIENT_AND_DIFFUSE || pname == GL_COLOR_INDEXES) ? 0 : E;
	double v;
	if (!vector)
		v = is_float ? a[2].d : (double)(int32)a[2].u;
	else if (!value_at(a[2].u, is_float, v))
		return 0;
	return v < 0 || v > 128 ? V : 0;
}

uint32 check_TexEnv(Context *, int f, const Arg *a)
{
	const uint32 target = a[0].u, pname = a[1].u;
	const bool vector = f == F_glTexEnvfv || f == F_glTexEnviv, is_float = f == F_glTexEnvf || f == F_glTexEnvfv;
	if (target == GL_TEXTURE_FILTER_CONTROL_EXT)
		return pname == GL_TEXTURE_LOD_BIAS_EXT ? 0 : E;
	if (target != GL_TEXTURE_ENV)
		return E;
	if (pname == GL_TEXTURE_ENV_COLOR)
		return vector ? 0 : E;
	const int kind = combine_value(pname);
	if (pname != GL_TEXTURE_ENV_MODE && kind == COMBINE_NOT)
		return E;
	double v;
	if (!vector)
		v = is_float ? a[2].d : (double)(int32)a[2].u;
	else if (!value_at(a[2].u, is_float, v))
		return 0;
	if (pname == GL_TEXTURE_ENV_MODE)
		return v == GL_MODULATE || v == GL_DECAL || v == GL_BLEND || v == GL_REPLACE || v == GL_ADD || v == GL_COMBINE_EXT
			? 0 : E;
	// The combiner's values. The errors are those of EXT_texture_env_combine
	// as ARB_texture_env_combine widens it (its issue 7): GL_SUBTRACT_ARB is
	// a function, and the third argument takes every operand the first two
	// take. The dot products are functions of the colour only
	// (ARB_texture_env_dot3's errors). Apple's 1.2.4 took all of these
	// without an error, whatever the value, and kept none.
	if (kind == COMBINE_SCALE)
		return v == 1 || v == 2 || v == 4 ? 0 : V;
	const uint32 e = v >= 0 && v < 65536 && v == (double)(uint32)v ? (uint32)v : 0xffffffffu;
	switch (kind) {
	case COMBINE_FUNCTION_RGB:
		if (e == GL_DOT3_RGB_ARB || e == GL_DOT3_RGBA_ARB || e == GL_DOT3_RGB_EXT || e == GL_DOT3_RGBA_EXT)
			return 0;
		// Fall through
	case COMBINE_FUNCTION_ALPHA:
		return e == GL_REPLACE || e == GL_MODULATE || e == GL_ADD || e == GL_ADD_SIGNED_EXT || e == GL_INTERPOLATE_EXT
			|| e == GL_SUBTRACT_ARB ? 0 : E;
	case COMBINE_SOURCE:
		// ARB_texture_env_crossbar: the texture of a unit by its number, of
		// the units there are
		if (e >= GL_TEXTURE0_ARB && e - GL_TEXTURE0_ARB < (uint32)units_available() && crossbar_available())
			return 0;
		return e == GL_TEXTURE || e == GL_CONSTANT_EXT || e == GL_PRIMARY_COLOR_EXT || e == GL_PREVIOUS_EXT ? 0 : E;
	case COMBINE_OPERAND_RGB:
		return e >= GL_SRC_COLOR && e <= GL_ONE_MINUS_SRC_ALPHA ? 0 : E;
	}
	return e == GL_SRC_ALPHA || e == GL_ONE_MINUS_SRC_ALPHA ? 0 : E;		// COMBINE_OPERAND_ALPHA
}

uint32 check_GetTexEnv(Context *, int, const Arg *a)
{
	if (a[0].u == GL_TEXTURE_FILTER_CONTROL_EXT)
		return a[1].u == GL_TEXTURE_LOD_BIAS_EXT ? 0 : E;
	return a[0].u == GL_TEXTURE_ENV && (a[1].u == GL_TEXTURE_ENV_MODE || a[1].u == GL_TEXTURE_ENV_COLOR
		|| combine_value(a[1].u) != COMBINE_NOT) ? 0 : E;
}

uint32 check_TexParameter(Context *, int f, const Arg *a)
{
	const uint32 target = a[0].u, pname = a[1].u;
	const bool vector = f == F_glTexParameterfv || f == F_glTexParameteriv;
	const bool is_float = f == F_glTexParameterf || f == F_glTexParameterfv;
	if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D && target != GL_TEXTURE_3D)
		return E;
	if (pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_PRIORITY || pname == GL_TEXTURE_MAX_ANISOTROPY_EXT)
		return 0;
	// OpenGL 1.2's level parameters (3.8.3), which Apple's refuses, and
	// GL_TEXTURE_WRAP_R, which only a 3D texture has a use for and every texture keeps
	const bool levels = pname == GL_TEXTURE_BASE_LEVEL || pname == GL_TEXTURE_MAX_LEVEL;
	const bool lods = pname == GL_TEXTURE_MIN_LOD || pname == GL_TEXTURE_MAX_LOD;
	if (pname != GL_TEXTURE_MIN_FILTER && pname != GL_TEXTURE_MAG_FILTER && pname != GL_TEXTURE_WRAP_S
			&& pname != GL_TEXTURE_WRAP_T && pname != GL_TEXTURE_WRAP_R && !levels && !lods)
		return E;
	double v;
	if (!vector)
		v = is_float ? a[2].d : (double)(int32)a[2].u;
	else if (!value_at(a[2].u, is_float, v))
		return 0;
	if (lods)
		return 0;
	if (levels)
		return v < 0 ? V : 0;
	if (pname == GL_TEXTURE_MAG_FILTER)
		return v == GL_NEAREST || v == GL_LINEAR ? 0 : E;
	if (pname == GL_TEXTURE_MIN_FILTER)
		return v == GL_NEAREST || v == GL_LINEAR || (v >= GL_NEAREST_MIPMAP_NEAREST && v <= GL_LINEAR_MIPMAP_LINEAR) ? 0 : E;
	return v == GL_CLAMP || v == GL_REPEAT || v == GL_CLAMP_TO_EDGE_SGIS ? 0 : E;
}

uint32 check_GetTexParameter(Context *, int, const Arg *a)
{
	const uint32 pname = a[1].u;
	// A proxy has no such state (3.8.7)
	if (a[0].u != GL_TEXTURE_1D && a[0].u != GL_TEXTURE_2D && a[0].u != GL_TEXTURE_3D)
		return E;
	if (pname == GL_TEXTURE_WRAP_R || (pname >= GL_TEXTURE_MIN_LOD && pname <= GL_TEXTURE_MAX_LEVEL))
		return 0;
	return pname == GL_TEXTURE_MIN_FILTER || pname == GL_TEXTURE_MAG_FILTER || pname == GL_TEXTURE_WRAP_S
		|| pname == GL_TEXTURE_WRAP_T || pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_PRIORITY
		|| pname == GL_TEXTURE_RESIDENT || pname == GL_TEXTURE_MAX_ANISOTROPY_EXT ? 0 : E;
}

// Sphere mapping is for s and t, reflection and normal mapping for s, t and r
uint32 check_TexGen(Context *, int f, const Arg *a)
{
	const uint32 coord = a[0].u, pname = a[1].u;
	if (coord < GL_S || coord > GL_Q)
		return E;
	// A plane is four values: the calls that give one cannot set it (2.10.4)
	if (pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE)
		return f == F_glTexGendv || f == F_glTexGenfv || f == F_glTexGeniv ? 0 : E;
	if (pname != GL_TEXTURE_GEN_MODE)
		return E;
	double v;
	switch (f) {
	case F_glTexGend: case F_glTexGenf: v = a[2].d; break;
	case F_glTexGeni: v = (double)(int32)a[2].u; break;
	case F_glTexGendv:
		if (a[2].u == 0 || !readable(a[2].u, 8))
			return 0;
		v = bed(host_addr(a[2].u));
		break;
	default:
		if (!value_at(a[2].u, f == F_glTexGenfv, v))
			return 0;
		break;
	}
	if (v == GL_EYE_LINEAR || v == GL_OBJECT_LINEAR)
		return 0;
	if (v == GL_SPHERE_MAP)
		return coord <= GL_T ? 0 : E;
	if (v == GL_NORMAL_MAP_NV || v == GL_REFLECTION_MAP_NV)
		return coord <= GL_R ? 0 : E;
	return E;
}

uint32 check_GetTexGen(Context *, int, const Arg *a)
{
	if (a[0].u < GL_S || a[0].u > GL_Q)
		return E;
	return a[1].u == GL_TEXTURE_GEN_MODE || a[1].u == GL_OBJECT_PLANE || a[1].u == GL_EYE_PLANE ? 0 : E;
}

// A name that was bound as a texture of the other kind stays that kind
uint32 check_BindTexture(Context *c, int, const Arg *a)
{
	if (a[0].u != GL_TEXTURE_1D && a[0].u != GL_TEXTURE_2D && a[0].u != GL_TEXTURE_3D)
		return E;
	if (a[1].u == 0)
		return 0;
	const Texture *t = find_texture(c, a[1].u);
	return t && t->target && t->target != a[0].u ? O : 0;
}

uint32 check_Count(Context *, int, const Arg *a)
{
	return (int32)a[0].u < 0 ? V : 0;
}

// The types each array takes, a bit each from GL_BYTE
const uint32 T_BYTE = 1, T_UBYTE = 2, T_SHORT = 4, T_USHORT = 8, T_INT = 16, T_UINT = 32, T_FLOAT = 64, T_DOUBLE = 0x400;

uint32 check_array(int32 size, int lo, int hi, uint32 type, uint32 types, int32 stride)
{
	if (size < lo || size > hi)
		return V;
	if (type < GL_BYTE || type > GL_DOUBLE || !(types & (1u << (type - GL_BYTE))))
		return E;
	return stride < 0 ? V : 0;
}

uint32 check_ArrayPointer(Context *, int f, const Arg *a)
{
	const uint32 coords = T_SHORT | T_INT | T_FLOAT | T_DOUBLE;
	switch (f) {
	case F_glVertexPointer: return check_array((int32)a[0].u, 2, 4, a[1].u, coords, (int32)a[2].u);
	case F_glTexCoordPointer: return check_array((int32)a[0].u, 1, 4, a[1].u, coords, (int32)a[2].u);
	case F_glColorPointer:
		return check_array((int32)a[0].u, 3, 4, a[1].u, coords | T_BYTE | T_UBYTE | T_USHORT | T_UINT, (int32)a[2].u);
	case F_glSecondaryColorPointerEXT:		// EXT_secondary_color: three values of any type
		return check_array((int32)a[0].u, 3, 3, a[1].u, coords | T_BYTE | T_UBYTE | T_USHORT | T_UINT, (int32)a[2].u);
	case F_glNormalPointer: return check_array(3, 3, 3, a[0].u, coords | T_BYTE, (int32)a[1].u);
	case F_glIndexPointer: return check_array(1, 1, 1, a[0].u, coords | T_UBYTE, (int32)a[1].u);
	}
	return (int32)a[0].u < 0 ? V : 0;		// glEdgeFlagPointer
}

uint32 check_InterleavedArrays(Context *, int, const Arg *a)
{
	if (a[0].u < GL_V2F || a[0].u > GL_T4F_C4F_N3F_V4F)
		return E;
	return (int32)a[1].u < 0 ? V : 0;
}

// A negative first element is not refused
uint32 check_DrawArrays(Context *, int, const Arg *a)
{
	if (a[0].u > GL_POLYGON)
		return E;
	return (int32)a[2].u < 0 ? V : 0;
}

// glDrawRangeElements has the range before the count, and its end is not
// below its start (2.8)
uint32 check_DrawElements(Context *, int f, const Arg *a)
{
	const int at = f == F_glDrawRangeElements ? 2 : 0;
	if (a[0].u > GL_POLYGON)
		return E;
	if ((int32)a[1 + at].u < 0 || (at && a[2].u < a[1].u))
		return V;
	return index_size(a[2 + at].u) ? 0 : E;
}

uint32 check_Begin(Context *, int, const Arg *a)
{
	return a[0].u > GL_POLYGON ? E : 0;
}

uint32 check_End(Context *c, int, const Arg *)
{
	return c->in_begin ? 0 : O;
}

uint32 check_ActiveTexture(Context *, int, const Arg *a)
{
	return a[0].u >= GL_TEXTURE0_ARB && a[0].u - GL_TEXTURE0_ARB < (uint32)units_available() ? 0 : E;
}

// GL_EXT_compiled_vertex_array: one lock at a time
uint32 check_LockArrays(Context *c, int f, const Arg *a)
{
	if (f == F_glUnlockArraysEXT)
		return c->lock_count ? 0 : O;
	if ((int32)a[0].u < 0 || (int32)a[1].u <= 0)
		return V;
	return c->lock_count ? O : 0;
}

uint32 check_ClipPlane(Context *, int, const Arg *a)
{
	return a[0].u >= GL_CLIP_PLANE0 && a[0].u < GL_CLIP_PLANE0 + 6 ? 0 : E;
}

uint32 check_GetLight(Context *, int, const Arg *a)
{
	const uint32 pname = a[1].u;
	if (a[0].u < GL_LIGHT0 || a[0].u >= GL_LIGHT0 + (uint32)light::LIGHTS)
		return E;
	return (pname >= GL_AMBIENT && pname <= GL_QUADRATIC_ATTENUATION) ? 0 : E;
}

uint32 check_GetMaterial(Context *, int, const Arg *a)
{
	const uint32 pname = a[1].u;
	if (a[0].u != GL_FRONT && a[0].u != GL_BACK)
		return E;
	return pname == GL_EMISSION || pname == GL_SHININESS || (pname >= GL_AMBIENT && pname <= GL_SPECULAR)
		|| pname == GL_COLOR_INDEXES ? 0 : E;
}

const struct { int f; Check check; } checks[] = {
	{F_glEnable, check_Enable}, {F_glDisable, check_Enable}, {F_glIsEnabled, check_IsEnabled},
	{F_glEnableClientState, check_ClientState}, {F_glDisableClientState, check_ClientState},
	{F_glBlendFunc, check_BlendFunc}, {F_glDepthFunc, check_CompareFunc}, {F_glAlphaFunc, check_CompareFunc},
	{F_glStencilFunc, check_CompareFunc}, {F_glStencilOp, check_StencilOp}, {F_glCullFace, check_CullFace},
	{F_glFrontFace, check_FrontFace}, {F_glShadeModel, check_ShadeModel}, {F_glPolygonMode, check_PolygonMode},
	{F_glMatrixMode, check_MatrixMode}, {F_glDrawBuffer, check_Buffer}, {F_glReadBuffer, check_Buffer},
	{F_glHint, check_Hint}, {F_glFogf, check_Fog}, {F_glFogi, check_Fog}, {F_glFogfv, check_Fog},
	{F_glFogiv, check_Fog}, {F_glLineWidth, check_Width}, {F_glPointSize, check_Width}, {F_glClear, check_Clear},
	{F_glLogicOp, check_LogicOp}, {F_glPixelStorei, check_PixelStore}, {F_glPixelStoref, check_PixelStore},
	{F_glPixelTransferf, check_PixelTransfer}, {F_glPixelTransferi, check_PixelTransfer},
	{F_glPixelMapfv, check_PixelMap}, {F_glPixelMapuiv, check_PixelMap}, {F_glPixelMapusv, check_PixelMap},
	{F_glGetPixelMapfv, check_GetPixelMap}, {F_glGetPixelMapuiv, check_GetPixelMap},
	{F_glGetPixelMapusv, check_GetPixelMap}, {F_glBlendEquationEXT, check_BlendEquationEXT},
	{F_glBlendEquation, check_BlendEquationEXT}, {F_glDrawRangeElements, check_DrawElements},
	{F_glLightModelf, check_LightModel}, {F_glLightModeli, check_LightModel}, {F_glLightModelfv, check_LightModel},
	{F_glLightModeliv, check_LightModel}, {F_glColorMaterial, check_ColorMaterial}, {F_glLightf, check_Light},
	{F_glLighti, check_Light}, {F_glLightfv, check_Light}, {F_glLightiv, check_Light},
	{F_glMaterialf, check_Material}, {F_glMateriali, check_Material}, {F_glMaterialfv, check_Material},
	{F_glMaterialiv, check_Material}, {F_glTexEnvf, check_TexEnv}, {F_glTexEnvi, check_TexEnv},
	{F_glTexEnvfv, check_TexEnv}, {F_glTexEnviv, check_TexEnv}, {F_glGetTexEnvfv, check_GetTexEnv},
	{F_glGetTexEnviv, check_GetTexEnv}, {F_glTexParameterf, check_TexParameter},
	{F_glTexParameteri, check_TexParameter}, {F_glTexParameterfv, check_TexParameter},
	{F_glTexParameteriv, check_TexParameter}, {F_glGetTexParameterfv, check_GetTexParameter},
	{F_glGetTexParameteriv, check_GetTexParameter}, {F_glTexGend, check_TexGen}, {F_glTexGenf, check_TexGen},
	{F_glTexGeni, check_TexGen}, {F_glTexGendv, check_TexGen}, {F_glTexGenfv, check_TexGen},
	{F_glTexGeniv, check_TexGen}, {F_glGetTexGendv, check_GetTexGen}, {F_glGetTexGenfv, check_GetTexGen},
	{F_glGetTexGeniv, check_GetTexGen}, {F_glBindTexture, check_BindTexture}, {F_glGenTextures, check_Count},
	{F_glDeleteTextures, check_Count}, {F_glAreTexturesResident, check_Count},
	{F_glPrioritizeTextures, check_Count}, {F_glVertexPointer, check_ArrayPointer},
	{F_glTexCoordPointer, check_ArrayPointer}, {F_glColorPointer, check_ArrayPointer},
	{F_glNormalPointer, check_ArrayPointer}, {F_glIndexPointer, check_ArrayPointer},
	{F_glSecondaryColorPointerEXT, check_ArrayPointer},
	{F_glEdgeFlagPointer, check_ArrayPointer}, {F_glInterleavedArrays, check_InterleavedArrays},
	{F_glDrawArrays, check_DrawArrays}, {F_glDrawElements, check_DrawElements},
	{F_glBegin, check_Begin}, {F_glEnd, check_End},
	{F_glActiveTextureARB, check_ActiveTexture}, {F_glClientActiveTextureARB, check_ActiveTexture},
	{F_glLockArraysEXT, check_LockArrays}, {F_glUnlockArraysEXT, check_LockArrays},
	{F_glClipPlane, check_ClipPlane}, {F_glGetClipPlane, check_ClipPlane}, {F_glGetLightfv, check_GetLight},
	{F_glGetLightiv, check_GetLight}, {F_glGetMaterialfv, check_GetMaterial},
	{F_glGetMaterialiv, check_GetMaterial}
	// glTexImage, glTexSubImage and the other calls that take or give an
	// image say what is wrong themselves (gl_texture.cpp, gl_raster.cpp)
};

// The calls that may come between glBegin and glEnd, besides the variants
// of glVertex, glColor and the rest (but not glRasterPos). The array
// pointer calls are client state, which Apple's does not refuse there.
// glNewList and glEndList say what is wrong themselves (gl_lists.cpp).
const int in_begin_calls[] = {
	F_glEnd, F_glNewList, F_glEndList, F_glMaterialf, F_glMateriali, F_glMaterialfv, F_glMaterialiv, F_glEdgeFlag, F_glEdgeFlagv,
	F_glCallList, F_glCallLists, F_glArrayElement, F_glEvalCoord1d, F_glEvalCoord1dv, F_glEvalCoord1f,
	F_glEvalCoord1fv, F_glEvalCoord2d, F_glEvalCoord2dv, F_glEvalCoord2f, F_glEvalCoord2fv, F_glEvalPoint1,
	F_glEvalPoint2, F_glVertexPointer, F_glColorPointer, F_glTexCoordPointer, F_glNormalPointer, F_glIndexPointer,
	F_glEdgeFlagPointer, F_glSecondaryColorPointerEXT,
	F_glSecondaryColor3bEXT, F_glSecondaryColor3bvEXT, F_glSecondaryColor3dEXT, F_glSecondaryColor3dvEXT,
	F_glSecondaryColor3fEXT, F_glSecondaryColor3fvEXT, F_glSecondaryColor3iEXT, F_glSecondaryColor3ivEXT,
	F_glSecondaryColor3sEXT, F_glSecondaryColor3svEXT, F_glSecondaryColor3ubEXT, F_glSecondaryColor3ubvEXT,
	F_glSecondaryColor3uiEXT, F_glSecondaryColor3uivEXT, F_glSecondaryColor3usEXT, F_glSecondaryColor3usvEXT
};

}	// namespace

Check call_checks[F_COUNT];
bool call_in_begin[F_COUNT];

void make_checks()
{
	for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++)
		call_checks[checks[i].f] = checks[i].check;
	for (size_t i = 0; i < sizeof(in_begin_calls) / sizeof(in_begin_calls[0]); i++)
		call_in_begin[in_begin_calls[i]] = true;
}

// The capabilities of glEnable. The colour tables are not among Apple's,
// nor are GL_TEXTURE_3D and GL_COLOR_SUM_EXT, which are here all the same:
// OpenGL 1.2's 3D textures and EXT_secondary_color.
bool valid_capability(uint32 cap)
{
	switch (cap) {
	case GL_TEXTURE_3D: case GL_COLOR_SUM_EXT:
	// The imaging subset's stages (gl_imaging.h), which Apple's refuses
	case gl_imaging::COLOR_TABLE: case gl_imaging::POST_CONVOLUTION_COLOR_TABLE: case gl_imaging::POST_COLOR_MATRIX_COLOR_TABLE:
	case gl_imaging::CONVOLUTION_1D: case gl_imaging::CONVOLUTION_2D: case gl_imaging::SEPARABLE_2D:
	case gl_imaging::HISTOGRAM: case gl_imaging::MINMAX:
	case GL_POINT_SMOOTH: case GL_LINE_SMOOTH: case GL_LINE_STIPPLE: case GL_POLYGON_SMOOTH: case GL_POLYGON_STIPPLE:
	case GL_CULL_FACE: case GL_LIGHTING: case GL_COLOR_MATERIAL: case GL_FOG: case GL_DEPTH_TEST: case GL_STENCIL_TEST:
	case GL_NORMALIZE: case GL_ALPHA_TEST: case GL_DITHER: case GL_BLEND: case GL_INDEX_LOGIC_OP: case GL_COLOR_LOGIC_OP:
	case GL_SCISSOR_TEST: case GL_TEXTURE_GEN_S: case GL_TEXTURE_GEN_T: case GL_TEXTURE_GEN_R: case GL_TEXTURE_GEN_Q:
	case GL_TEXTURE_1D: case GL_TEXTURE_2D: case GL_AUTO_NORMAL: case GL_RESCALE_NORMAL_EXT:
	case GL_POLYGON_OFFSET_POINT: case GL_POLYGON_OFFSET_LINE: case GL_POLYGON_OFFSET_FILL:
		return true;
	}
	return (cap >= GL_MAP1_COLOR_4 && cap <= GL_MAP1_VERTEX_4) || (cap >= GL_MAP2_COLOR_4 && cap <= GL_MAP2_VERTEX_4)
		|| (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6) || (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + (uint32)light::LIGHTS);
}

}	// namespace gl
