/*
 *  gpu.h - Drawing on the host's GPU: targets, textures, triangles, read-back
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GPU_H
#define GPU_H

/*
 *  What the guest-facing services that draw in 3D (the RAVE engine, the
 *  guest's OpenGL) ask of the host's GPU. It names no host API: gpu_sdl.cpp
 *  is behind it in the emulator, and a pretend GPU in tests/opengl.
 */

#include "gpu_draw.h"

namespace gpu {

// There is to be no GPU, and DriverName() gives 'why'. It has no effect
// once the GPU was tried: call it before anything else here.
void Forbid(const char *why);

// Whether there is a GPU to draw with. False sends the engine back to its
// own rasteriser.
bool Available();
const char *DriverName();

// With 'stencil', the target has an 8-bit stencil buffer if the device
// can make a depth-stencil texture of that format; TargetHasStencil()
// says which it got.
void *TargetNew(int w, int h, bool stencil = false);
bool TargetHasStencil(void *target);
void TargetDelete(void *target);

// One more colour buffer for 'target', of its size: a target of its own
// to draw on, clear and read, whose depth and stencil buffers are those of
// 'target' (a clear of them through either clears them for both). It
// starts with every channel 0. What is pending for one of the two is not
// kept in order with the other's: Flush() the one before drawing on the
// other. It costs what a target does less the depth buffer: the colour
// texture and the read-back buffer, 4 bytes a pixel each. NULL if it
// cannot be made. Delete it before 'target'.
void *TargetNewColor(void *target);

// Pixels are 0xAARRGGBB
void *TextureNew(int w, int h, const uint32_t *argb);
void TextureUpdate(void *texture, int w, int h, const uint32_t *argb);
void TextureDelete(void *texture);

// A texture with room for mipmaps, its contents undefined until updated,
// and an update of part of one level. An update waits for the drawing
// that uses the texture's old contents.
void *TextureNewLevels(int w, int h, int levels);
void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32_t *argb);

// An update of level 0's texels that nothing drawn so far reads, such as a
// part of the texture not yet drawn with: it waits for no drawing. Updates
// at the same y, each just right of the one before, may go to the GPU as
// one: the texels below the shorter ones, down to the tallest one's
// bottom, then become 0.
void TextureUpdateFresh(void *texture, int x, int y, int w, int h, const uint32_t *argb);

// A 3D texture of w by h by d texels, with room for mipmaps, its contents
// undefined until updated, and an update of a box of one level: d images
// of w by h, the nearest first. NULL where Volumes() is false.
void *TextureNew3D(int w, int h, int d, int levels);
void TextureUpdateBox(void *texture, int level, int x, int y, int z, int w, int h, int d, const uint32_t *argb);

// Whether the GPU path draws 3D textures and Draw()'s 'more': false where
// the shaders built into the executable are older (see RAVE_SHADERS_DXIL_MORE)
bool Volumes();

// How many texture units the GPU path draws: 2, or 1 where the shaders
// built into the executable have no second sampler (see RAVE_SHADERS_DXIL_UNITS)
int TextureUnits();

// Whether the GPU path draws State's combiners (TEXOP_COMBINE): false where
// the shaders built into the executable are older (see RAVE_SHADERS_DXIL_COMBINE)
bool Combiners();

// Says that combiners may be drawn later, so that what they need is made
// ready meanwhile, without waiting here: OpenGL calls it for each context.
// A draw that comes first waits; one that was never announced makes it then.
void PrepareCombiners();

// Triangles: n is a multiple of three. 'more' is NULL, or n of them, one
// for each vertex.
void Draw(void *target, const State &state, const Vertex *v, int n, const VertexMore *more = NULL);
// Triangles of an antialiased shape: each fragment's alpha is multiplied by
// the part of its pixel the shape covers, after texturing and before the
// alpha test. c[i] goes with v[i] (see Cover), and has its VertexMore.
void DrawCovered(void *target, const State &state, const Vertex *v, const Cover *c, int n);
// The whole target; colour is a r g b, depth goes to 1, stencil to
// 'stencil_value' (only if the target has one)
void Clear(void *target, bool color, bool depth, const float *argb, bool stencil = false, uint8_t stencil_value = 0);
void Discard(void *target);			// Forget what was drawn since the last Finish()

// Draw what is pending, the clears too, and read nothing back
void Flush(void *target);

// As Flush() (target may be NULL), and the texture uploads waiting too;
// then wait until the GPU has done all the work it was given, for every
// target. The part of target's picture that was read after the last Wait(),
// with nothing drawn in between, is read back in this wait too, so that the
// same read after this one meets the GPU no more. With nothing sent to the
// GPU since the last Wait(), it does not wait.
void Wait(void *target);

// Draw what is pending and read the picture back as 0xAARRGGBB
bool Finish(void *target, uint32_t *pixels);

// As Finish(), for the part w by h at x, y (rows counted from the top, as
// Finish() gives them) of the picture alone: it goes to its place in
// 'pixels', which is the whole picture's size, and the rest of 'pixels' is
// left as it was. Only that part comes back from the GPU, and none of it
// does when nothing was drawn or cleared since the last read-back held it.
bool FinishRect(void *target, uint32_t *pixels, int x, int y, int w, int h);

// Draw what is pending and send for the picture, without waiting for it.
// The next Finish() or FinishRect() waits for it and returns it (or the
// part), if nothing was drawn or cleared since; anything else that sends
// work to the GPU for the target waits for it first.
bool FinishLater(void *target);

// As Finish(), without the copy: the picture where the GPU left it, w * h
// words of 0xAARRGGBB, to be read until FinishUnmap(). NULL where that is
// not to be had (a host of the other byte order, a failure): use Finish().
const uint32_t *FinishMap(void *target);
void FinishUnmap(void *target);

}

#endif
