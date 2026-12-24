/*
 *  gl_context.h - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_CONTEXT_H
#define GL_CONTEXT_H

#include "sysdeps.h"
#include "gl_log.h"

#include <string>

namespace gl {

// The calls, numbered as in the guest library
enum {
#define GL_FUNCTION(n, name, ret, args) F_##name = n,
#include "gl_functions.inc"
#undef GL_FUNCTION
	F_COUNT
};

// One argument of a call
struct Arg {
	uint32 u;		// Integer and pointer arguments
	double d;		// Floating-point arguments
};

// What the pixel format gives a context
struct Format {
	bool double_buffer = false;
	int32 color = 32, alpha = 0, depth = 0, stencil = 0;
	int32 accum = 0;		// Bits a channel of the accumulation buffer, 0 for none
};

// The depth bits a drawable with a depth buffer is said to have:
// GL_DEPTH_BITS and aglDescribePixelFormat's AGL_DEPTH_SIZE. Apple's
// software renderer says 32 whatever size was asked for (1, 16, 24), and
// 0 where none was; so does this. What is real: Format::depth is the size
// asked for (16 or 24) and only says whether there is a depth buffer; the
// buffer itself is the GPU module's, 32 bits of floating point, or 24 of
// fixed point with the stencil where the GPU has no D32F S8 (gpu_sdl.cpp).
const int32 DEPTH_BITS_SAID = 32;

// The auxiliary buffers every context has: 4, as Apple's software renderer
// has whatever the pixel format asked for. This is the one place that says
// how many: GL_AUX_BUFFERS, glDrawBuffer and glReadBuffer (GL_AUXn past
// this is GL_INVALID_OPERATION), aglChoosePixelFormat (more
// AGL_AUX_BUFFERS than this match no format), aglDescribePixelFormat and
// aglDescribeRenderer follow it. Each is a colour buffer of the
// drawable's size, made when glDrawBuffer or glReadBuffer first names it
// (select_buffers in gl_context.cpp), so one that is never named costs
// nothing; the depth, stencil and accumulation buffers are the context's.
const uint32 AUX_BUFFERS = 4;

// What an application's contexts share: textures, and the names of
// textures and display lists
struct Shared;
Shared *SharedNew();
void SharedDelete(Shared *s);

struct Context;
Context *ContextNew(Shared *s, const Format &f);
void ContextDelete(Context *c);

// The size of the drawable. The picture is lost when it changes. False
// if there is nothing to draw with.
bool ContextSetSize(Context *c, int w, int h);
void ContextGetSize(const Context *c, int &w, int &h);

// A call other than an agl one, with this context current
uint32 ContextCall(Context *c, int f, const Arg *a);

// Makes the display list 'name' one glBitmap of w by h bits (the bottom row
// first, rows of (w + 7) / 8 bytes, the leftmost bit highest) with that
// origin and that move of the raster position: aglUseFont's lists. With
// w or h 0 the list only moves the raster position.
void ContextBitmapList(Context *c, uint32 name, int w, int h, float xorig, float yorig, float xmove, float ymove,
	const uint8 *bits);

// Whether glFlush and glFinish should show the picture: the context
// draws to the front buffer
bool ContextDrawsToFront(const Context *c);

// aglCopyContext: all of src's attribute groups into dst, as Apple's
// copies them whatever the mask
void ContextCopy(Context *dst, const Context *src);

// glGetString(GL_VERSION): the version of OpenGL the library answers as.
// Every command and name of that version is there (OpenGL 1.2.1, 6.1.11;
// tests/opengl/test_gl12_version.inc walks them). Apple's OpenGL 1.2.4 said
// "1.1" with its software renderer.
const char *const version_string = "1.2";

// glGetString(GL_EXTENSIONS): the extensions that work (gl_query.cpp)
std::string ExtensionString();

// Draw what is pending and read the picture: w * h pixels of 0xAARRGGBB,
// top row first
bool ContextRead(Context *c, uint32 *pixels);

// Draw what is pending and send for the picture without waiting for it:
// ContextRead() returns it, if no call came in between
bool ContextReadLater(Context *c);

// As ContextRead(), without the copy: the picture in the GPU's own buffer,
// until ContextReadUnmap(). NULL: use ContextRead().
const uint32 *ContextReadMap(Context *c);
void ContextReadUnmap(Context *c);

}

#endif
