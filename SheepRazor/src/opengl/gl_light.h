/*
 *  gl_light.h - OpenGL 1.1 lighting equation, per vertex, on plain numbers
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  Nothing here knows about guest memory or contexts: gl_context.cpp fills
 *  in the state and the eye-space position and normal of each vertex, and
 *  takes back the front and back colours. tests/opengl/test_light.cpp
 *  checks it alone.
 *
 *  Conventions: 4x4 matrices are column-major as OpenGL keeps them, so the
 *  element at row r, column c is m[c * 4 + r]. Colours are r, g, b, a.
 */

#ifndef GL_LIGHT_H
#define GL_LIGHT_H

#include <math.h>
#include <stddef.h>

namespace gl {
namespace light {

const int LIGHTS = 8;

// The material properties that glColorMaterial tracks
enum {
	CM_AMBIENT = 1, CM_DIFFUSE = 2, CM_SPECULAR = 4, CM_EMISSION = 8
};

// One light, in eye coordinates as glLight gave it
struct Light {
	bool on = false;
	float ambient[4] = {0, 0, 0, 1};
	float diffuse[4] = {0, 0, 0, 1};
	float specular[4] = {0, 0, 0, 1};
	float pos[4] = {0, 0, 1, 0};			// w 0 is a direction, else a point
	float dir[3] = {0, 0, -1};				// Spot direction, unit length
	float exponent = 0;
	float cutoff = 180;						// Degrees; 180 means no spot
	float kc = 1, kl = 0, kq = 0;			// Attenuation
};

struct Material {
	float ambient[4] = {0.2f, 0.2f, 0.2f, 1};
	float diffuse[4] = {0.8f, 0.8f, 0.8f, 1};
	float specular[4] = {0, 0, 0, 1};
	float emission[4] = {0, 0, 0, 1};
	float shininess = 0;					// 0 to 128
};

// Everything the lighting equation reads
struct State {
	bool lighting = false;
	bool two_side = false;
	bool local_viewer = false;
	bool specular_vector = false;			// GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE: the highlight by the reflection of the light, not the half vector
	// GL_LIGHT_MODEL_COLOR_CONTROL is GL_SEPARATE_SPECULAR_COLOR (OpenGL 1.2,
	// 2.13.1): the highlights make a secondary colour, added after texturing
	bool separate_specular = false;
	float ambient[4] = {0.2f, 0.2f, 0.2f, 1};	// The light model's
	Light light[LIGHTS];
	Material front, back;
	bool colour_material = false;
	bool cm_front = true, cm_back = true;		// The faces glColorMaterial names
	int cm_props = CM_AMBIENT | CM_DIFFUSE;

	State()
	{
		light[0].diffuse[0] = light[0].diffuse[1] = light[0].diffuse[2] = 1;
		light[0].specular[0] = light[0].specular[1] = light[0].specular[2] = 1;
	}
};

inline float clamp01(float x)
{
	return x < 0 ? 0 : x > 1 ? 1 : x;
}

inline float dot3(const float *a, const float *b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Scales v to unit length; a zero vector stays as it is
inline void unit3(float *v)
{
	const float len = sqrtf(dot3(v, v));
	if (len > 0) {
		v[0] /= len;
		v[1] /= len;
		v[2] /= len;
	}
}

// A normal in eye coordinates: multiplied by the inverse transpose of the
// upper 3x3 of the modelview matrix m, which is what keeps it at right
// angles to the surface. Without normalize the length is kept, as OpenGL
// does with GL_NORMALIZE off. A singular matrix gives its cofactors, which
// is no inverse but at least no NaN.
inline void transform_normal(const float *m, const float *n, float *out, bool normalize)
{
	const float a00 = m[0], a01 = m[4], a02 = m[8];
	const float a10 = m[1], a11 = m[5], a12 = m[9];
	const float a20 = m[2], a21 = m[6], a22 = m[10];
	// Cofactors C[i][j] of a[i][j]; the inverse transpose is C / det
	const float c00 = a11 * a22 - a12 * a21, c01 = a12 * a20 - a10 * a22, c02 = a10 * a21 - a11 * a20;
	const float c10 = a02 * a21 - a01 * a22, c11 = a00 * a22 - a02 * a20, c12 = a01 * a20 - a00 * a21;
	const float c20 = a01 * a12 - a02 * a11, c21 = a02 * a10 - a00 * a12, c22 = a00 * a11 - a01 * a10;
	const float det = a00 * c00 + a01 * c01 + a02 * c02;
	const float scale = fabsf(det) > 1e-30f ? 1 / det : 1;
	out[0] = scale * (c00 * n[0] + c01 * n[1] + c02 * n[2]);
	out[1] = scale * (c10 * n[0] + c11 * n[1] + c12 * n[2]);
	out[2] = scale * (c20 * n[0] + c21 * n[1] + c22 * n[2]);
	if (normalize)
		unit3(out);
}

// What GL_RESCALE_NORMAL multiplies a transformed normal by: one over the
// length of the third row of the inverse of the modelview matrix m's upper
// 3x3 (OpenGL 1.2, 2.10.3). It makes a unit normal unit again where m
// scales all three axes alike, and only there. 1 for a singular matrix.
inline float rescale_factor(const float *m)
{
	const float a00 = m[0], a01 = m[4], a02 = m[8];
	const float a10 = m[1], a11 = m[5], a12 = m[9];
	const float a20 = m[2], a21 = m[6], a22 = m[10];
	// The third row of the inverse is the cofactors of the third column, over the determinant
	const float c02 = a10 * a21 - a11 * a20, c12 = a01 * a20 - a00 * a21, c22 = a00 * a11 - a01 * a10;
	const float det = a02 * c02 + a12 * c12 + a22 * c22;
	const float len = sqrtf(c02 * c02 + c12 * c12 + c22 * c22);
	return fabsf(det) > 1e-30f && len > 0 ? fabsf(det) / len : 1;
}

// Replaces the material properties that the colour tracks by cur
inline void apply_colour(Material &m, int props, const float *cur)
{
	for (int k = 0; k < 4; k++) {
		if (props & CM_AMBIENT) m.ambient[k] = cur[k];
		if (props & CM_DIFFUSE) m.diffuse[k] = cur[k];
		if (props & CM_SPECULAR) m.specular[k] = cur[k];
		if (props & CM_EMISSION) m.emission[k] = cur[k];
	}
}

// glColor, while colour material is on: the tracked properties of the
// faces it names take the colour
inline void track_colour(State &s, const float *cur)
{
	if (!s.colour_material)
		return;
	if (s.cm_front)
		apply_colour(s.front, s.cm_props, cur);
	if (s.cm_back)
		apply_colour(s.back, s.cm_props, cur);
}

// One face's colour at a point with eye-space position eye (already divided
// by w) and unit normal n, from its material m. Clamped to [0, 1] unless
// clamp says not; alpha is the material's diffuse alpha. 'sec', where
// given, gets the secondary colour, three values: the highlights with a
// separate specular colour, which 'out' is then without, and else 0.
//
// APART says at compile time whether the highlights are kept apart, so that
// lighting without them is the code it was before there was a secondary
// colour: one function for both made every lit vertex slower.
template <bool APART> inline void face_colour_as(const State &s, const float *eye, const float *n, const Material &m,
	float *out, bool clamp, float *sec)
{
	const bool separate = APART;
	float highlight[3] = {0, 0, 0};
	float V[3] = {0, 0, 1};				// Infinite viewer
	if (s.local_viewer) {
		V[0] = -eye[0];
		V[1] = -eye[1];
		V[2] = -eye[2];
		unit3(V);
		if (V[0] == 0 && V[1] == 0 && V[2] == 0)
			V[2] = 1;
	}
	for (int k = 0; k < 3; k++)
		out[k] = m.emission[k] + s.ambient[k] * m.ambient[k];

	for (int i = 0; i < LIGHTS; i++) {
		const Light &l = s.light[i];
		if (!l.on)
			continue;
		float L[3], att = 1, spot = 1;
		if (l.pos[3] == 0) {
			L[0] = l.pos[0];
			L[1] = l.pos[1];
			L[2] = l.pos[2];
			unit3(L);
		} else {
			const float w = l.pos[3];
			const float d[3] = {l.pos[0] / w - eye[0], l.pos[1] / w - eye[1], l.pos[2] / w - eye[2]};
			const float dist = sqrtf(dot3(d, d));
			if (dist > 0) {
				L[0] = d[0] / dist;
				L[1] = d[1] / dist;
				L[2] = d[2] / dist;
			} else {
				L[0] = L[1] = 0;
				L[2] = 1;
			}
			const float den = l.kc + l.kl * dist + l.kq * dist * dist;
			att = den > 0 ? 1 / den : 1;
		}
		if (l.cutoff < 180) {
			// Inside the cone when the light's direction is within cutoff of the spot direction
			const float cosine = -dot3(L, l.dir);
			const float cutoff_cos = cosf(l.cutoff * 0.017453293f);
			spot = cosine < cutoff_cos ? 0 : powf(cosine > 0 ? cosine : 0, l.exponent);
		}
		const float ndl = dot3(n, L);
		const float diff = ndl > 0 ? ndl : 0;
		float spec = 0;
		if (ndl > 0) {
			// The half vector's angle with the normal, or with
			// GL_APPLE_specular_vector the reflected light's with the viewer
			float H[3] = {L[0] + V[0], L[1] + V[1], L[2] + V[2]};
			unit3(H);
			const float R[3] = {2 * ndl * n[0] - L[0], 2 * ndl * n[1] - L[1], 2 * ndl * n[2] - L[2]};
			const float ndh = s.specular_vector ? dot3(R, V) : dot3(n, H);
			// With a shininess of 0 the power is 1 all over the lit side (2.13.1: 0 to the 0 is 1)
			spec = m.shininess == 0 ? 1 : powf(ndh > 0 ? ndh : 0, m.shininess);
		}
		if (!separate)
			for (int k = 0; k < 3; k++)
				out[k] += att * spot * (l.ambient[k] * m.ambient[k] + diff * l.diffuse[k] * m.diffuse[k]
					+ spec * l.specular[k] * m.specular[k]);
		else
			for (int k = 0; k < 3; k++) {
				out[k] += att * spot * (l.ambient[k] * m.ambient[k] + diff * l.diffuse[k] * m.diffuse[k]);
				highlight[k] += att * spot * spec * l.specular[k] * m.specular[k];
			}
	}
	if (clamp)
		for (int k = 0; k < 3; k++)
			out[k] = clamp01(out[k]);
	if (APART)
		for (int k = 0; k < 3; k++)
			sec[k] = clamp ? clamp01(highlight[k]) : highlight[k];
	out[3] = clamp01(m.diffuse[3]);
}

inline void face_colour(const State &s, const float *eye, const float *n, const Material &m, float *out,
	bool clamp = true, float *sec = NULL)
{
	if (sec && s.separate_specular)
		face_colour_as<true>(s, eye, n, m, out, clamp, sec);
	else {
		face_colour_as<false>(s, eye, n, m, out, clamp, NULL);
		if (sec)
			sec[0] = sec[1] = sec[2] = 0;
	}
}

// The front and back colours of a vertex at eye-space position eye, with
// unit normal n (before any flip), and the current colour cur. With two-sided
// lighting the back colour is the same computation with -n and the back
// material; otherwise it equals the front colour.
// front_sec and back_sec get the secondary colours where APART says so
// (see face_colour_as); vertex_colour() below chooses.
template <bool APART> inline void vertex_colour_as(const State &s, const float *eye, const float *n, const float *cur,
	float *front, float *back, bool clamp, float *front_sec, float *back_sec)
{
	Material f = s.front, b = s.back;
	if (s.colour_material) {
		if (s.cm_front)
			apply_colour(f, s.cm_props, cur);
		if (s.cm_back)
			apply_colour(b, s.cm_props, cur);
	}
	face_colour_as<APART>(s, eye, n, f, front, clamp, front_sec);
	if (s.two_side) {
		const float nb[3] = {-n[0], -n[1], -n[2]};
		face_colour_as<APART>(s, eye, nb, b, back, clamp, back_sec);
	} else {
		for (int k = 0; k < 4; k++)
			back[k] = front[k];
		if (APART)
			for (int k = 0; k < 3; k++)
				back_sec[k] = front_sec[k];
	}
}

// front_sec and back_sec, where given (both or neither), get the secondary
// colours: the highlights where they are kept apart, and else 0
inline void vertex_colour(const State &s, const float *eye, const float *n, const float *cur,
	float *front, float *back, bool clamp = true, float *front_sec = NULL, float *back_sec = NULL)
{
	if (front_sec && back_sec && s.separate_specular)
		vertex_colour_as<true>(s, eye, n, cur, front, back, clamp, front_sec, back_sec);
	else {
		vertex_colour_as<false>(s, eye, n, cur, front, back, clamp, NULL, NULL);
		for (int k = 0; k < 3 && front_sec; k++)
			front_sec[k] = 0;
		for (int k = 0; k < 3 && back_sec; k++)
			back_sec[k] = 0;
	}
}

}	// namespace light
}	// namespace gl

#endif
