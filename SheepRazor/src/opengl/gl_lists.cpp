/*
 *  gl_lists.cpp - Display lists: recording calls and running them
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
 *  A list keeps the calls made between glNewList and glEndList. A call
 *  that reads guest memory has its data copied when it is recorded, and a
 *  list runs with those copies in place of the guest's memory (gl_guest.h).
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

// --- Display lists ---

// Calls that a display list does not keep: they act even while one is compiled
const int unlisted_calls[] = {
	F_glGetError, F_glGetString, F_glGetIntegerv, F_glGetBooleanv, F_glGetFloatv, F_glGetDoublev, F_glIsEnabled,
	F_glIsList, F_glIsTexture, F_glGenLists, F_glGenTextures, F_glDeleteLists, F_glDeleteTextures, F_glEndList,
	F_glFlush, F_glFinish, F_glVertexPointer, F_glColorPointer, F_glTexCoordPointer, F_glNormalPointer,
	F_glEnableClientState, F_glDisableClientState, F_glPixelStorei, F_glPixelStoref, F_glReadPixels,
	F_glAreTexturesResident, F_glGetTexParameterfv, F_glGetTexParameteriv, F_glGetTexEnvfv, F_glGetTexEnviv,
	F_glGetTexLevelParameteriv, F_glGetTexLevelParameterfv, F_glGetPointerv, F_glPushClientAttrib,
	F_glPopClientAttrib, F_glLockArraysEXT, F_glUnlockArraysEXT, F_glGetClipPlane, F_glGetLightfv,
	F_glGetLightiv, F_glGetMapdv, F_glGetMapfv, F_glGetMapiv, F_glGetMaterialfv, F_glGetMaterialiv,
	F_glGetPixelMapfv, F_glGetPixelMapuiv, F_glGetPixelMapusv, F_glGetPolygonStipple, F_glGetTexGendv,
	F_glGetTexGenfv, F_glGetTexGeniv, F_glGetTexImage, F_glFeedbackBuffer, F_glSelectBuffer, F_glRenderMode,
	F_glIndexPointer, F_glEdgeFlagPointer, F_glInterleavedArrays, F_glClientActiveTextureARB,
	// An extension's name for an OpenGL 1.2 call: its handler makes that
	// call, which the list then keeps
	F_glTexImage3DEXT, F_glTexSubImage3DEXT, F_glCopyTexSubImage3DEXT, F_glDrawRangeElementsEXT,
	// The imaging subset's queries
	F_glGetColorTable, F_glGetColorTableParameterfv, F_glGetColorTableParameteriv, F_glGetConvolutionFilter,
	F_glGetConvolutionParameterfv, F_glGetConvolutionParameteriv, F_glGetSeparableFilter, F_glGetHistogram,
	F_glGetHistogramParameterfv, F_glGetHistogramParameteriv, F_glGetMinmax, F_glGetMinmaxParameterfv,
	F_glGetMinmaxParameteriv, -1
};


// --- Display lists: recording ---

const int MAX_LIST_DEPTH = 64;						// glCallList inside glCallList, as GL_MAX_LIST_NESTING
const uint64 COPY_LIMIT = 16u << 20;				// Bytes in one copy of guest memory
const uint64 BLOB_LIMIT = 64u << 20;				// Bytes of copies in one list

// Bytes per name in glCallLists, for its type; 0 if the type is not one
static int name_size(uint32 type)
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
static uint64 image_extent(const ClientAttribs &ca, int w, int h, uint32 format, uint32 type)
{
	if (image_error(format, type) || w <= 0 || h <= 0)
		return 0;
	if (ca.unpack_skip_rows < 0 || ca.unpack_skip_pixels < 0)
		return 0;
	const gl_image::Layout l = gl_image::layout(unpack_store(ca), w, h, format, type);
	return (uint64)l.skip + l.bytes;
}

// A copy of size bytes of guest memory at addr, kept by the list: the
// address they have while it runs. 0 if they cannot be copied.
static uint32 copy_guest(DisplayList &L, uint32 addr, uint64 size)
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
static void snapshot_arrays(Context *c, DisplayList &L, Command &cmd, uint32 lo, uint32 hi)
{
	ClientAttribs s = c->ca;
	ArrayPtr *arrays[4 + MAX_UNITS] = {&s.vertex, &s.color, &s.texcoord[0], &s.texcoord[1], &s.normal, &s.secondary};
	for (int k = 0; k < 4 + MAX_UNITS; k++) {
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

// The argument of a call that points to values the call reads, and how many
// bytes of them (0: none to copy). False for a call with no such argument,
// or whose data takes more working out (see record).
static bool pointer_read(int f, const Arg *a, int &arg, uint64 &bytes)
{
	const Immediate &im = immediate[f];
	if (im.what != IM_NONE) {
		if (!im.vector)
			return false;
		arg = im.what == IM_MULTITEXCOORD ? 1 : 0;
		bytes = (uint64)im.count * type_size(im.type);
		return true;
	}
	switch (f) {
	// Compressed images: the bytes the call says there are
	case F_glCompressedTexImage1DARB: case F_glCompressedTexSubImage1DARB:
		arg = 6; bytes = (int32)a[5].u > 0 ? a[5].u : 0; return true;
	case F_glCompressedTexImage2DARB: arg = 7; bytes = (int32)a[6].u > 0 ? a[6].u : 0; return true;
	case F_glCompressedTexImage3DARB: case F_glCompressedTexSubImage2DARB:
		arg = 8; bytes = (int32)a[7].u > 0 ? a[7].u : 0; return true;
	case F_glCompressedTexSubImage3DARB: arg = 10; bytes = (int32)a[9].u > 0 ? a[9].u : 0; return true;
	case F_glLoadMatrixf: case F_glMultMatrixf: arg = 0; bytes = 64; return true;
	case F_glLoadMatrixd: case F_glMultMatrixd: arg = 0; bytes = 128; return true;
	case F_glTexParameterfv: case F_glTexParameteriv:
		arg = 2;
		bytes = a[1].u != GL_TEXTURE_BORDER_COLOR ? 4 : 16;
		return true;
	case F_glTexEnvfv: case F_glTexEnviv: arg = 2; bytes = a[1].u == GL_TEXTURE_ENV_COLOR ? 16 : 4; return true;
	case F_glLightfv: case F_glLightiv:
		arg = 2;
		bytes = a[1].u == GL_SPOT_DIRECTION ? 12 : a[1].u >= GL_AMBIENT && a[1].u <= GL_POSITION ? 16 : 4;
		return true;
	case F_glMaterialfv: case F_glMaterialiv:
		arg = 2;
		bytes = a[1].u == GL_SHININESS ? 4 : a[1].u == GL_COLOR_INDEXES ? 12 : 16;
		return true;
	case F_glLightModelfv: case F_glLightModeliv: arg = 1; bytes = a[0].u == GL_LIGHT_MODEL_AMBIENT ? 16 : 4; return true;
	case F_glLoadTransposeMatrixfARB: case F_glMultTransposeMatrixfARB: arg = 0; bytes = 64; return true;
	case F_glLoadTransposeMatrixdARB: case F_glMultTransposeMatrixdARB: arg = 0; bytes = 128; return true;
	case F_glEdgeFlagv: arg = 0; bytes = 1; return true;
	case F_glPixelMapfv: case F_glPixelMapuiv: case F_glPixelMapusv: {
		const int32 n = (int32)a[1].u;
		arg = 2;
		bytes = n > 0 && n <= MAX_PIXEL_MAP ? (uint64)n * (f == F_glPixelMapusv ? 2 : 4) : 0;
		return true;
	}
	case F_glTexGenfv: case F_glTexGeniv: case F_glTexGendv:
		// As tex_gen reads them: one value for the mode, four for a plane
		arg = 2;
		bytes = (a[1].u == GL_TEXTURE_GEN_MODE ? 1 : 4) * (f == F_glTexGendv ? 8 : 4);
		return true;
	case F_glClipPlane: arg = 1; bytes = 32; return true;
	// The imaging subset's: four values, or the border mode alone
	case F_glColorTableParameterfv: case F_glColorTableParameteriv: arg = 2; bytes = 16; return true;
	case F_glConvolutionParameterfv: case F_glConvolutionParameteriv:
		arg = 2; bytes = a[1].u == gl_imaging::CONVOLUTION_BORDER_MODE ? 4 : 16; return true;
	case F_glFogfv: case F_glFogiv: arg = 1; bytes = a[0].u == GL_FOG_COLOR ? 16 : 4; return true;
	case F_glCallLists: {
		const int size = name_size(a[1].u);
		const int32 n = (int32)a[0].u;
		arg = 2;
		bytes = n > 0 && size > 0 ? (uint64)n * size : 0;
		return true;
	}
	}
	return false;
}

// glDrawElements: its indices, and the array data from the least to the
// greatest of them
static void record_draw_elements(Context *c, DisplayList &L, Command &cmd, const Arg *a, Arg *x)
{
	const int32 count = (int32)a[1].u;
	const int size = index_size(a[2].u);
	if (count <= 0 || size == 0 || a[3].u == 0 || (uint64)count * size > COPY_LIMIT || !in_ram(a[3].u, count * size))
		return;
	const uint8 *p = Mac2HostAddr(a[3].u);
	uint32 lo = 0xffffffff, hi = 0;
	for (int i = 0; i < count; i++) {
		const uint32 index = read_index(p, size, i);
		if (index < lo) lo = index;
		if (index > hi) hi = index;
	}
	const uint32 at = copy_guest(L, a[3].u, (uint64)count * size);
	if (!at)
		return;
	x[3].u = at;
	if (hi - lo < 0x100000)
		snapshot_arrays(c, L, cmd, lo, hi);
}

// A call that takes an image (5.4: the image is read when the list is made,
// under the pixel storage of that moment): the image, and that pixel
// storage. False for a call that takes none.
static bool record_image(Context *c, DisplayList &L, Command &cmd, int f, const Arg *a, Arg *x)
{
	int w, h, at;
	uint32 format, type;
	switch (f) {
	case F_glTexImage2D: w = (int32)a[3].u; h = (int32)a[4].u; format = a[6].u; type = a[7].u; at = 8; break;
	case F_glTexSubImage2D: w = (int32)a[4].u; h = (int32)a[5].u; format = a[6].u; type = a[7].u; at = 8; break;
	case F_glTexImage1D: w = (int32)a[3].u; h = 1; format = a[5].u; type = a[6].u; at = 7; break;
	case F_glTexSubImage1D: w = (int32)a[3].u; h = 1; format = a[4].u; type = a[5].u; at = 6; break;
	case F_glDrawPixels: w = (int32)a[0].u; h = (int32)a[1].u; format = a[2].u; type = a[3].u; at = 4; break;
	case F_glBitmap: w = (int32)a[0].u; h = (int32)a[1].u; format = GL_COLOR_INDEX; type = GL_BITMAP; at = 6; break;
	// The imaging subset's tables and filters (gl_imaging.cpp): one row, but for the 2D filter
	case F_glColorTable: case F_glColorSubTable: case F_glConvolutionFilter1D:
		w = (int32)a[2].u; h = 1; format = a[3].u; type = a[4].u; at = 5; break;
	case F_glConvolutionFilter2D: w = (int32)a[2].u; h = (int32)a[3].u; format = a[4].u; type = a[5].u; at = 6; break;
	default: return false;
	}
	if (a[at].u == 0)
		return true;
	const uint64 extent = image_extent(c->ca, w, h, format, type);
	if (uint32 copy = copy_guest(L, a[at].u, extent)) {
		x[at].u = copy;
		cmd.snap = (int)L.snaps.size();
		L.snaps.push_back(c->ca);
	}
	return true;
}

// glTexImage3D and glTexSubImage3D: the images, from the first byte of the
// first one skipped to the last byte of the last one read
static void record_image_3d(Context *c, DisplayList &L, Command &cmd, int f, const Arg *a, Arg *x)
{
	// Width, height and depth are 3 to 5 for glTexImage3D, 5 to 7 for glTexSubImage3D
	const int at = f == F_glTexImage3D ? 3 : 5, last = f == F_glTexImage3D ? 9 : 10;
	const int w = (int32)a[at].u, h = (int32)a[at + 1].u, d = (int32)a[at + 2].u;
	const uint32 format = a[last - 2].u, type = a[last - 1].u;
	const ClientAttribs &ca = c->ca;
	if (a[last].u == 0 || d <= 0 || ca.unpack_skip_images < 0 || ca.unpack_image_height < 0)
		return;
	const uint64 one = image_extent(ca, w, h, format, type);
	if (!one)
		return;
	const gl_image::Layout l = gl_image::layout(unpack_store(ca), w, h, format, type);
	const uint64 image_bytes = gl_image::extent_mul(l.row_bytes, (uint32)(ca.unpack_image_height > 0 ? ca.unpack_image_height : h));
	const uint64 before_last = gl_image::extent_mul((uint64)ca.unpack_skip_images + d - 1, image_bytes);
	if (uint32 copy = copy_guest(L, a[last].u, gl_image::extent_add(before_last, one))) {
		x[last].u = copy;
		cmd.snap = (int)L.snaps.size();
		L.snaps.push_back(c->ca);
	}
}

// Records one call of the list being made. Calls that read guest memory
// get copies of what they read.
void record(Context *c, int f, const Arg *a)
{
	// glDrawRangeElements is kept as the glDrawElements it draws as, unless
	// it is the error it will be when the list runs
	if (f == F_glDrawRangeElements && a[2].u >= a[1].u) {
		const Arg b[4] = {a[0], a[3], a[4], a[5]};
		record(c, F_glDrawElements, b);
		return;
	}
	DisplayList &L = *c->compiling;
	Command cmd;
	cmd.f = f;
	cmd.first = (uint32)L.args.size();
	cmd.snap = -1;
	for (int i = 0; i < call_nargs[f]; i++)
		L.args.push_back(a[i]);
	Arg *x = L.args.data() + cmd.first;	// Used before the next push_back only

	int arg;
	uint64 bytes;
	if (pointer_read(f, a, arg, bytes)) {
		if (a[arg].u)
			if (uint32 at = copy_guest(L, a[arg].u, bytes))
				x[arg].u = at;
	} else if (f == F_glRectdv || f == F_glRectfv || f == F_glRectiv || f == F_glRectsv) {
		// Two corners, each a pair
		const uint64 pair = f == F_glRectdv ? 16 : f == F_glRectsv ? 4 : 8;
		for (int k = 0; k < 2; k++)
			if (a[k].u)
				if (uint32 at = copy_guest(L, a[k].u, pair))
					x[k].u = at;
	} else if (f == F_glMap1f || f == F_glMap1d || f == F_glMap2f || f == F_glMap2d) {
		// The control points, from the first to the last the strides reach
		const bool two = f == F_glMap2f || f == F_glMap2d;
		const int at_arg = two ? 9 : 5;
		int dim;
		const int k = map_values(a[0].u, dim);
		const int64 last = two ? ((int64)(int32)a[4].u - 1) * (int32)a[3].u + ((int64)(int32)a[8].u - 1) * (int32)a[7].u
			: ((int64)(int32)a[4].u - 1) * (int32)a[3].u;
		if (k && last >= 0 && a[at_arg].u)
			if (uint32 at = copy_guest(L, a[at_arg].u, (uint64)(last + k) * (f == F_glMap1d || f == F_glMap2d ? 8 : 4)))
				x[at_arg].u = at;
	} else if (f == F_glSeparableFilter2D) {
		// A row of the width and a column of the height, each an image of one row
		const uint64 extent[2] = {image_extent(c->ca, (int32)a[2].u, 1, a[4].u, a[5].u),
			image_extent(c->ca, (int32)a[3].u, 1, a[4].u, a[5].u)};
		for (int k = 0; k < 2; k++)
			if (a[6 + k].u)
				if (uint32 at = copy_guest(L, a[6 + k].u, extent[k])) {
					x[6 + k].u = at;
					cmd.snap = (int)L.snaps.size();
				}
		if (cmd.snap >= 0)
			L.snaps.push_back(c->ca);
	} else if (f == F_glPolygonStipple) {
		// The pattern, and the pixel storage that says which bit comes first
		if (a[0].u)
			if (uint32 at = copy_guest(L, a[0].u, 128)) {
				x[0].u = at;
				cmd.snap = (int)L.snaps.size();
				L.snaps.push_back(c->ca);
			}
	} else if (f == F_glDrawElements)
		record_draw_elements(c, L, cmd, a, x);
	else if (f == F_glDrawArrays) {
		const int32 first = (int32)a[1].u, count = (int32)a[2].u;
		if (count > 0 && first >= 0)
			snapshot_arrays(c, L, cmd, first, first + count - 1);
	} else if (f == F_glArrayElement) {
		const int32 i = (int32)a[0].u;
		if (i >= 0)
			snapshot_arrays(c, L, cmd, i, i);
	} else if (f == F_glTexImage3D || f == F_glTexSubImage3D)
		record_image_3d(c, L, cmd, f, a, x);
	else
		record_image(c, L, cmd, f, a, x);
	L.cmds.push_back(cmd);
}


// --- Display lists: running ---

// Runs the calls of a list, with its copies in place of the guest memory
static void run_list(Context *c, const DisplayList &L)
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

static void call_list(Context *c, uint32 name)
{
	const std::map<uint32, std::shared_ptr<DisplayList> >::iterator it = c->shared->lists.find(name);
	if (it == c->shared->lists.end())
		return;
	const std::shared_ptr<DisplayList> keep = it->second;	// Kept whatever the list does to the table
	run_list(c, *keep);
}

static void call_lists(Context *c, const Arg *a)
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

// glGenLists: the lowest run of range names not in use, as Apple's gives them
static uint32 gen_lists(Context *c, int32 range)
{
	if (range < 0) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (range == 0)
		return 0;
	Shared *s = c->shared;
	for (uint32 base = 1, tries = 0; tries < 0x100000; base++, tries++) {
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

static uint32 on_GenLists(Context *c, int, const Arg *a)
{
	return gen_lists(c, (int32)a[0].u);
}

static uint32 on_NewList(Context *c, int, const Arg *a)
{
	if (c->list_mode) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	// Between glBegin and glEnd it is an error, and the list is begun all
	// the same, as in Apple's: the glEnd that follows goes into the list
	if (c->in_begin)
		set_error(c, GL_INVALID_OPERATION);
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
	c->list_name = a[0].u;
	return 0;
}

void ContextBitmapList(Context *c, uint32 name, int w, int h, float xorig, float yorig, float xmove, float ymove,
	const uint8 *bits)
{
	if (name == 0 || w < 0 || h < 0)
		return;
	const std::shared_ptr<DisplayList> list = std::make_shared<DisplayList>();
	DisplayList &L = *list;
	Command cmd;
	cmd.f = F_glBitmap;
	cmd.first = 0;
	cmd.snap = 0;
	L.args.resize(7);
	L.args[0].u = (uint32)w;
	L.args[1].u = (uint32)h;
	L.args[2].d = xorig; L.args[3].d = yorig; L.args[4].d = xmove; L.args[5].d = ymove;
	L.args[0].d = L.args[1].d = L.args[6].d = 0;
	L.args[2].u = L.args[3].u = L.args[4].u = L.args[5].u = 0;
	const size_t size = (size_t)((w + 7) / 8) * h;
	if (size && bits) {
		L.blob.assign(bits, bits + size);
		L.args[6].u = BLOB_BASE;
	} else
		L.args[0].u = L.args[1].u = L.args[6].u = 0;
	// The rows are packed to the byte, whatever the application's pixel storage is
	ClientAttribs ca;
	ca.unpack_alignment = 1;
	L.snaps.push_back(ca);
	L.cmds.push_back(cmd);
	c->shared->lists[name] = list;
}

static uint32 on_EndList(Context *c, int, const Arg *)
{
	if (!c->list_mode) {
		set_error(c, GL_INVALID_OPERATION);
		return 0;
	}
	c->list_mode = 0;
	c->compiling.reset();
	return 0;
}

static uint32 on_CallList(Context *c, int, const Arg *a)
{
	if (a[0].u == 0) {			// 5.4: no list has the name 0
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	call_list(c, a[0].u);
	return 0;
}

static uint32 on_CallLists(Context *c, int, const Arg *a)
{
	call_lists(c, a);
	return 0;
}

static uint32 on_IsList(Context *c, int, const Arg *a)
{
	// A name glGenLists gave is a list from then on, as in Apple's
	return c->shared->lists.count(a[0].u) || c->shared->reserved_lists.count(a[0].u) ? GL_TRUE : GL_FALSE;
}

static uint32 on_DeleteLists(Context *c, int, const Arg *a)
{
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

static uint32 on_ListBase(Context *c, int, const Arg *a)
{
	c->list_base = a[0].u;
	return 0;
}

const CallEntry lists_calls[] = {
	{F_glGenLists, on_GenLists},
	{F_glNewList, on_NewList},
	{F_glEndList, on_EndList},
	{F_glCallList, on_CallList},
	{F_glCallLists, on_CallLists},
	{F_glIsList, on_IsList},
	{F_glDeleteLists, on_DeleteLists},
	{F_glListBase, on_ListBase},
	{-1, NULL}
};

}	// namespace gl
