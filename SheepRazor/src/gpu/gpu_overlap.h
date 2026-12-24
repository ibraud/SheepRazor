/*
 *  gpu_overlap.h - Whether two triangles lie over each other
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  For drawing that reads the target through a copy of it (OpenGL's logic
 *  ops in gpu_sdl.cpp): triangles that share no pixel can be drawn from one
 *  copy, and a triangle over an earlier one needs a copy that has the
 *  earlier one in it. Plain arithmetic, with no GPU: tests/opengl runs it.
 */

#ifndef GPU_OVERLAP_H
#define GPU_OVERLAP_H

#include "gpu_draw.h"

namespace gpu {

// The pixels a triangle may draw on: x0, y0 inclusive, x1, y1 exclusive
struct Box {
	int x0, y0, x1, y1;
};

inline Box triangle_box(const Vertex *v)
{
	float lx = v[0].x, hx = lx, ly = v[0].y, hy = ly;
	for (int i = 1; i < 3; i++) {
		if (v[i].x < lx) lx = v[i].x;
		if (v[i].x > hx) hx = v[i].x;
		if (v[i].y < ly) ly = v[i].y;
		if (v[i].y > hy) hy = v[i].y;
	}
	// Past any target's size: the caller clips to the target's
	// (not named "far", which the Windows headers define)
	const float edge = 1 << 20;
	lx = lx > -edge ? (lx < edge ? lx : edge) : -edge;
	hx = hx > -edge ? (hx < edge ? hx : edge) : -edge;
	ly = ly > -edge ? (ly < edge ? ly : edge) : -edge;
	hy = hy > -edge ? (hy < edge ? hy : edge) : -edge;
	Box b;
	b.x0 = (int)lx - 1; b.y0 = (int)ly - 1;
	b.x1 = (int)hx + 2; b.y1 = (int)hy + 2;
	return b;
}

inline bool boxes_overlap(const Box &a, const Box &b)
{
	return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

// Whether two triangles (three vertices each, in pixels) have area in
// common. Triangles that only touch, along an edge or at a corner, do not:
// the GPU gives a pixel on a shared edge to one of them. Each edge of both
// is tried as a line that has the triangles on either side of it.
inline bool triangles_overlap(const Vertex *a, const Vertex *b)
{
	const Vertex *t[2] = {a, b};
	for (int k = 0; k < 2; k++)
		for (int i = 0; i < 3; i++) {
			const Vertex &p = t[k][i], &q = t[k][(i + 1) % 3];
			const float nx = q.y - p.y, ny = p.x - q.x;
			if (nx == 0 && ny == 0)
				continue;
			float lo[2], hi[2];
			for (int m = 0; m < 2; m++) {
				lo[m] = hi[m] = t[m][0].x * nx + t[m][0].y * ny;
				for (int j = 1; j < 3; j++) {
					const float d = t[m][j].x * nx + t[m][j].y * ny;
					if (d < lo[m]) lo[m] = d;
					if (d > hi[m]) hi[m] = d;
				}
			}
			// A ten-thousandth of a pixel of overlap holds no pixel's centre
			const float eps = 1e-4f * ((nx < 0 ? -nx : nx) + (ny < 0 ? -ny : ny));
			if (hi[0] <= lo[1] + eps || hi[1] <= lo[0] + eps)
				return false;
		}
	return true;
}

}

#endif
