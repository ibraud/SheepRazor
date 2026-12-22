/*
 *  rave_renderer.cpp - The choice of what draws a RAVE draw context, and
 *                      the host's GPU as one of the two
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"
#include "rave_renderer.h"
#include "rave_soft.h"
#include "rave_gpu.h"

namespace rave {

namespace {

// rave_gpu collects triangles and draws them at Finish(), which reads the
// picture back
class GpuRenderer : public Renderer {
public:
	GpuRenderer(void *target, uint32 *pixels) : target(target), pixels(pixels) {}
	~GpuRenderer() { rave_gpu::TargetDelete(target); }

	void Triangle(const State &state, const Vertex &v0, const Vertex &v1, const Vertex &v2, bool has_w)
	{
		State s = state;
		if (s.texture)
			s.texture = ((const Picture *)s.texture)->gpu;
		Vertex v[3] = { v0, v1, v2 };
		if (!has_w)
			v[0].inv_w = v[1].inv_w = v[2].inv_w = 1.0f;
		rave_gpu::Draw(target, s, v, 3);
	}

	// A rectangle with the bitmap as its texture, drawn where its alpha is at least a half
	void Bitmap(const Picture &t, int bx, int by)
	{
		State s;
		s.z_func = rave_gpu::CMP_NONE; s.z_write = false; s.persp_z = false; s.blend = rave_gpu::BLEND_INTERPOLATE;
		s.texture = t.gpu; s.filter = false; s.tex_op = 0; s.alpha_func = rave_gpu::CMP_GE; s.alpha_ref = 0.5f;
		Vertex q[6];
		static const int corner[6][2] = { {0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1} };
		for (int k = 0; k < 6; k++) {
			Vertex &v = q[k];
			v.x = bx + corner[k][0] * t.w; v.y = by + corner[k][1] * t.h; v.z = 0; v.inv_w = 1;
			v.r = v.g = v.b = v.a = 1; v.u = corner[k][0]; v.v = corner[k][1];
			v.kr = v.kg = v.kb = 1; v.sr = v.sg = v.sb = 0;
		}
		rave_gpu::Draw(target, s, q, 6);
	}

	void ClearColor(const float *argb) { rave_gpu::Clear(target, true, false, argb); }
	void ClearDepth() { rave_gpu::Clear(target, false, true, NULL); }
	void Discard() { rave_gpu::Discard(target); }
	bool Finish() { return rave_gpu::Finish(target, pixels); }

private:
	void *target;
	uint32 *pixels;
};

}	// namespace

Renderer *NewRenderer(int w, int h, uint32 *pixels, const uint8 *clip, std::string *drawn_by)
{
	// The GPU draws every pixel; the clip is applied when the picture is put
	// where the guest wants it
	void *target = rave_gpu::Available() ? rave_gpu::TargetNew(w, h) : NULL;
	if (target) {
		*drawn_by = rave_gpu::DriverName();
		return new GpuRenderer(target, pixels);
	}
	// Without a GPU, the driver's name is the reason
	*drawn_by = std::string("the rasteriser here (") + rave_gpu::DriverName() + ")";
	return NewSoftRenderer(w, h, pixels, clip);
}

void PictureNew(Picture &p)
{
	if (rave_gpu::Available())
		p.gpu = rave_gpu::TextureNew(p.w, p.h, &p.argb[0]);
}

void PictureChanged(Picture &p, bool same_size)
{
	if (!p.gpu)
		return;
	if (same_size)
		rave_gpu::TextureUpdate(p.gpu, p.w, p.h, &p.argb[0]);
	else {
		rave_gpu::TextureDelete(p.gpu);
		p.gpu = rave_gpu::TextureNew(p.w, p.h, &p.argb[0]);
	}
}

void PictureDelete(Picture &p)
{
	rave_gpu::TextureDelete(p.gpu);
	p.gpu = NULL;
}

}
