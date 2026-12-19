/*
 *  test_light.cpp - gl_light.h against lighting results worked out by hand
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor. GNU GPL, version 2
 *  or later.
 *
 *  Each expected colour is worked out from the OpenGL 1.1 lighting
 *  equation for a point and light set up in the case: the numbers in the
 *  comments are the terms. Not copied from the header.
 */

#include "../../SheepRazor/src/opengl/gl_light.h"

#include <math.h>
#include <stdio.h>

using namespace gl::light;

namespace {

int cases = 0, bad = 0;

void expect(const char *name, const float *got, const float *want, int n)
{
	cases++;
	for (int k = 0; k < n; k++)
		if (!(fabsf(got[k] - want[k]) < 1e-4f)) {
			printf("FAIL %s: component %d is %g, want %g\n", name, k, got[k], want[k]);
			bad++;
			return;
		}
}

const float ORIGIN[3] = {0, 0, 0};
const float UP[3] = {0, 0, 1};
const float S = 0.70710678f;			// sin and cos of 45 degrees

// Front colour of a vertex at the origin with normal n
void front_at(const State &s, const float *eye, const float *n, float *out)
{
	float back[4];
	vertex_colour(s, eye, n, s.front.diffuse, out, back);
}

State lit()
{
	State s;
	s.lighting = true;
	s.light[0].on = true;
	return s;
}

}	// namespace

int main()
{
	// --- Diffuse and ambient ---
	// Head on: ambient 0.2 * 0.2 (light model times material), plus
	// diffuse 0.8 * N.L 1 * white 1 = 0.84 in each of r, g and b; alpha is 1.
	{
		State s = lit();
		float out[4], want[4] = {0.84f, 0.84f, 0.84f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("head on", out, want, 4);
	}
	// 60 degrees: N.L = 0.5, so 0.04 + 0.8 * 0.5 = 0.44
	{
		State s = lit();
		s.light[0].pos[1] = 0.8660254f;
		s.light[0].pos[2] = 0.5f;
		s.light[0].pos[3] = 0;
		float out[4], want[4] = {0.44f, 0.44f, 0.44f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("60 degrees", out, want, 4);
	}
	// Light behind the surface: no diffuse, only the ambient 0.04
	{
		State s = lit();
		s.light[0].pos[2] = -1;
		s.light[0].pos[3] = 0;
		float out[4], want[4] = {0.04f, 0.04f, 0.04f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("light behind", out, want, 4);
	}
	// No light on: the light model's ambient alone, 0.04
	{
		State s = lit();
		s.light[0].on = false;
		float out[4], want[4] = {0.04f, 0.04f, 0.04f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("no light on", out, want, 4);
	}
	// Two lights add: light 1 has diffuse red 0.1, so r is 0.84 + 0.8 * 0.1
	{
		State s = lit();
		s.light[1].on = true;
		s.light[1].diffuse[0] = 0.1f;
		s.light[1].pos[2] = 1;
		float out[4], want[4] = {0.92f, 0.84f, 0.84f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("two lights", out, want, 4);
	}
	// Emission adds, and the light model's ambient can be taken away
	{
		State s = lit();
		s.front.emission[0] = 0.1f;
		s.ambient[0] = s.ambient[1] = s.ambient[2] = 0;
		float out[4], want[4] = {0.9f, 0.8f, 0.8f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("emission and no light model ambient", out, want, 4);
	}

	// --- Specular, with the half vector ---
	// L at 45 degrees, V = (0,0,1): H is 22.5 degrees from the normal, so
	// N.H = cos 22.5 = sqrt((1 + cos 45) / 2). Specular 0.5 white, shininess
	// 10: 0.04 + 0.8 * S + 0.5 * (N.H)^10.
	{
		State s = lit();
		s.light[0].pos[1] = S;
		s.light[0].pos[2] = S;
		s.light[0].pos[3] = 0;
		s.front.specular[0] = s.front.specular[1] = s.front.specular[2] = 0.5f;
		s.front.shininess = 10;
		const float cos225 = sqrtf((1 + S) / 2);
		const float v = 0.04f + 0.8f * S + 0.5f * powf(cos225, 10);
		float out[4], want[4] = {v, v, v, 1};
		front_at(s, ORIGIN, UP, out);
		expect("specular at 45 degrees", out, want, 4);
	}

	// --- Attenuation ---
	// Point light 10 above the origin. Linear 0.1: 1 / (1 + 0.1 * 10) = 0.5,
	// so 0.04 + 0.8 * 0.5 = 0.44. Quadratic 0.01: 1 / (1 + 0.01 * 100) = 0.5.
	{
		State s = lit();
		s.light[0].pos[2] = 10;
		s.light[0].pos[3] = 1;
		s.light[0].kl = 0.1f;
		float out[4], want[4] = {0.44f, 0.44f, 0.44f, 1};
		front_at(s, ORIGIN, UP, out);
		expect("linear attenuation", out, want, 4);
		s.light[0].kl = 0;
		s.light[0].kq = 0.01f;
		front_at(s, ORIGIN, UP, out);
		expect("quadratic attenuation", out, want, 4);
	}

	// --- Spotlights ---
	// Point light at (0,0,10) aimed down, vertex at (5,0,0): the direction
	// from the vertex to the light is (-5,0,10) / sqrt(125), so N.L = 2 / sqrt(5)
	// = 0.894427, and the light lies at 26.57 degrees from its axis.
	const float cosL = 2 / sqrtf(5);
	const float vertex[3] = {5, 0, 0};
	{
		State s = lit();
		s.light[0].pos[2] = 10;
		s.light[0].pos[3] = 1;
		s.light[0].dir[2] = -1;
		s.light[0].cutoff = 30;			// cos 30 = 0.866 < 0.894: inside
		float out[4], want[4] = {0.04f + 0.8f * cosL, 0.04f + 0.8f * cosL, 0.04f + 0.8f * cosL, 1};
		front_at(s, vertex, UP, out);
		expect("spot inside the cone, exponent 0", out, want, 4);
		s.light[0].exponent = 2;		// spot = 0.894427^2 = 0.8
		want[0] = want[1] = want[2] = 0.04f + 0.8f * cosL * 0.8f;
		front_at(s, vertex, UP, out);
		expect("spot inside the cone, exponent 2", out, want, 4);
		s.light[0].cutoff = 20;			// cos 20 = 0.940 > 0.894: outside
		want[0] = want[1] = want[2] = 0.04f;
		front_at(s, vertex, UP, out);
		expect("spot outside the cone", out, want, 4);
	}

	// --- Two-sided lighting ---
	// Normal pointing away from the light: front gets only the ambient
	// 0.04; the back, with -N, gets the head-on 0.84.
	{
		State s = lit();
		s.two_side = true;
		const float down[3] = {0, 0, -1};
		float front[4], back[4], cur[4] = {1, 1, 1, 1};
		vertex_colour(s, ORIGIN, down, cur, front, back);
		const float wf[4] = {0.04f, 0.04f, 0.04f, 1}, wb[4] = {0.84f, 0.84f, 0.84f, 1};
		expect("two-sided front", front, wf, 4);
		expect("two-sided back", back, wb, 4);
		s.two_side = false;
		vertex_colour(s, ORIGIN, down, cur, front, back);
		expect("one-sided back equals front", back, wf, 4);
	}

	// --- Colour material ---
	// Diffuse follows the colour (1, 0, 0, 0.5); ambient stays 0.2 * 0.2, and
	// the sum of red is clamped to 1. Alpha is the tracked diffuse alpha.
	{
		State s = lit();
		s.colour_material = true;
		s.cm_front = true;
		s.cm_back = false;
		s.cm_props = CM_DIFFUSE;
		const float cur[4] = {1, 0, 0, 0.5f};
		float front[4], back[4];
		vertex_colour(s, ORIGIN, UP, cur, front, back);
		const float want[4] = {1, 0.04f, 0.04f, 0.5f};
		expect("colour material, diffuse", front, want, 4);
	}

	// --- glColor tracking ---
	// track_colour sets the tracked properties of the named faces, so the
	// material keeps the colour after colour material is turned off
	{
		State s = lit();
		s.colour_material = true;
		s.cm_front = true;
		s.cm_back = false;
		s.cm_props = CM_AMBIENT | CM_DIFFUSE;
		const float cur[4] = {0.5f, 0.25f, 0, 1};
		track_colour(s, cur);
		const float wa[4] = {0.5f, 0.25f, 0, 1};
		expect("tracked ambient", s.front.ambient, wa, 4);
		expect("tracked diffuse", s.front.diffuse, wa, 4);
		const float bd[4] = {0.8f, 0.8f, 0.8f, 1};
		expect("untracked back diffuse", s.back.diffuse, bd, 4);
	}

	// --- Normals ---
	{
		const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
		float out[3];
		const float n[3] = {0, 0, 1};
		transform_normal(id, n, out, false);
		const float w1[3] = {0, 0, 1};
		expect("identity normal", out, w1, 3);

		const float sc2[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
		transform_normal(sc2, n, out, false);
		const float w2[3] = {0, 0, 0.5f};
		expect("uniform scale 2, kept length", out, w2, 3);
		transform_normal(sc2, n, out, true);
		expect("uniform scale 2, normalized", out, w1, 3);

		const float sc12[16] = {1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
		const float n011[3] = {0, 1, 1};
		transform_normal(sc12, n011, out, false);
		const float w3[3] = {0, 0.5f, 1};
		expect("scale (1,2,1), inverse transpose", out, w3, 3);
		transform_normal(sc12, n011, out, true);
		const float w4[3] = {0, 1 / sqrtf(5), 2 / sqrtf(5)};
		expect("scale (1,2,1), normalized", out, w4, 3);

		const float mirror[16] = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
		const float nx[3] = {1, 0, 0};
		transform_normal(mirror, nx, out, false);
		const float w5[3] = {-1, 0, 0};
		expect("mirror keeps the normal facing the surface", out, w5, 3);

		// Rotation of 90 degrees about x: the y axis goes to z
		const float rot[16] = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};
		const float ny[3] = {0, 1, 0};
		transform_normal(rot, ny, out, true);
		const float w6[3] = {0, 0, 1};
		expect("rotation", out, w6, 3);

		// Translation does not change a normal
		float tr[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1};
		transform_normal(tr, n, out, false);
		expect("translation", out, w1, 3);

		// A singular matrix gives no NaN
		const float zero[16] = {0};
		transform_normal(zero, n, out, true);
		const float w7[3] = {0, 0, 0};
		expect("singular matrix", out, w7, 3);
	}

	printf("%d cases, %d differ\n", cases, bad);
	return bad ? 1 : 0;
}
