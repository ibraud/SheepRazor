/*
 *  gl_pixelio.cpp - Pixel images in the guest's memory, and the state they go through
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
 *  glPixelStore, glPixelTransfer, glPixelMap and the stipple patterns, what
 *  glGet answers of them, and the guest's images through them (gl_image.h
 *  does the arithmetic). What is an error and what a value becomes is
 *  Apple's OpenGL 1.2.4 as measured: tests/opengl/apple-store.txt.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"
#include "gl_pixel_names.h"

#include <cmath>

namespace gl {

gl_image::Store unpack_store(const ClientAttribs &ca)
{
	gl_image::Store s;
	s.alignment = ca.unpack_alignment;
	s.row_length = ca.unpack_row_length;
	s.skip_rows = ca.unpack_skip_rows;
	s.skip_pixels = ca.unpack_skip_pixels;
	s.swap = ca.unpack_swap;
	s.lsb = ca.unpack_lsb;
	return s;
}

gl_image::Store pack_store(const ClientAttribs &ca)
{
	gl_image::Store s;
	s.alignment = ca.pack_alignment;
	s.row_length = ca.pack_row_length;
	s.skip_rows = ca.pack_skip_rows;
	s.skip_pixels = ca.pack_skip_pixels;
	s.swap = ca.pack_swap;
	s.lsb = ca.pack_lsb;
	return s;
}


// --- Images in the guest's memory ---

// Colours through the pixel transfer (OpenGL 1.2.1, 3.6.5): scale and bias
// and the colour maps, unless the colours came of colour indices
// ('indices'), which those steps pass by; then, where any of it is on,
// the imaging subset's stages (gl_imaging.h). 'dims' says which
// convolution filter the image meets: 1 for a 1D texture's, 2 for a 2D
// texture's and for glDrawPixels, glReadPixels and glCopyPixels, 0 for
// none. Convolution can make the image smaller: w and h are the result's.
// False if nothing is left of it (reduced to nothing, or taken by a
// sink). With 'clamp' the result is 0 to 1, as the final conversion makes
// it; without the imaging stages it always is.
bool transfer_image(Context *c, std::vector<float> &rgba, int &w, int &h, int dims, bool indices, bool clamp)
{
	const size_t pixels = (size_t)w * h;
	if (!imaging_on(c)) {
		if (!indices)
			gl_image::transfer_colors(c->a.transfer, c->maps, &rgba[0], pixels);
		return true;
	}
	if (!indices)
		gl_imaging::scale_bias_map(c->a.transfer, c->maps, &rgba[0], pixels);
	if (!gl_imaging::run(c->a.img, c->img, c->color_identity ? NULL : c->stacks[COLOR_STACK].back().m, rgba, w, h, dims,
			c->img_room))
		return false;
	if (clamp)
		for (size_t i = 0; i < rgba.size(); i++)
			rgba[i] = clamp01(rgba[i]);
	return true;
}

// The guest's w by h image of colours, or of colour indices, as red, green,
// blue and alpha after the pixel transfer (see transfer_image for 'dims',
// and for what becomes of w and h): four floats a pixel, the first row
// first. The caller has checked the format and type. False if the memory
// is not the guest's, or if the transfer leaves no image.
bool image_colors(Context *c, uint32 addr, int &w, int &h, uint32 format, uint32 type, std::vector<float> &rgba, int dims)
{
	const gl_image::Store st = unpack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (!readable_at(addr, l.skip, l.bytes))
		return false;
	const uint8 *src = host_addr(addr + (uint32)l.skip);
	const size_t pixels = (size_t)w * h;
	rgba.resize(pixels * 4);
	if (format == GL_COLOR_INDEX) {
		std::vector<float> &index = c->values;
		index.resize(pixels);
		for (int y = 0; y < h; y++)
			gl_image::unpack_value_row(src + (size_t)y * l.row_bytes, w, format, type, st.swap, st.lsb, l.bit0, &index[(size_t)y * w]);
		gl_image::indices_to_colors(c->a.transfer, c->maps, &index[0], pixels, &rgba[0]);
		return transfer_image(c, rgba, w, h, dims, true, true);
	}
	for (int y = 0; y < h; y++)
		gl_image::unpack_color_row(src + (size_t)y * l.row_bytes, w, format, type, st.swap, &rgba[(size_t)y * w * 4]);
	return transfer_image(c, rgba, w, h, dims, false, true);
}

// The guest's w by h image of stencil values or depths after the pixel
// transfer, one float a pixel
bool image_values(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, std::vector<float> &values)
{
	const gl_image::Store st = unpack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (!readable_at(addr, l.skip, l.bytes))
		return false;
	const uint8 *src = host_addr(addr + (uint32)l.skip);
	const size_t pixels = (size_t)w * h;
	values.resize(pixels);
	for (int y = 0; y < h; y++)
		gl_image::unpack_value_row(src + (size_t)y * l.row_bytes, w, format, type, st.swap, st.lsb, l.bit0, &values[(size_t)y * w]);
	if (format == GL_DEPTH_COMPONENT)
		gl_image::transfer_depth(c->a.transfer, &values[0], pixels);
	else
		gl_image::transfer_stencil(c->a.transfer, c->maps, &values[0], pixels);
	return true;
}

// Colours into the guest's memory as a w by h image of a format and type,
// through glPixelTransfer's scale, bias and maps (which changes rgba)
// unless 'transfer' is false: the caller has done all of the transfer
// then, or the call has none (glGetTexImage). 'written' (NULL: all) says
// which pixels to write; the others stay as they are in memory.
bool store_colors(Context *c, float *rgba, const uint8 *written, int w, int h, uint32 format, uint32 type, uint32 addr,
	bool transfer)
{
	const gl_image::Store st = pack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (!readable_at(addr, l.skip, l.bytes))
		return false;
	uint8 *dst = host_addr(addr + (uint32)l.skip);
	if (transfer)
		gl_image::transfer_colors(c->a.transfer, c->maps, rgba, (size_t)w * h);
	for (int y = 0; y < h; y++) {
		uint8 *row = dst + (size_t)y * l.row_bytes;
		const float *src = rgba + (size_t)y * w * 4;
		if (!written) {
			gl_image::pack_color_row(src, w, format, type, st.swap, row);
			continue;
		}
		// Runs of pixels to write
		const uint8 *m = written + (size_t)y * w;
		for (int x = 0; x < w; ) {
			while (x < w && !m[x])
				x++;
			const int start = x;
			while (x < w && m[x])
				x++;
			if (x > start)
				gl_image::pack_color_row(src + start * 4, x - start, format, type, st.swap, row + (size_t)start * l.group);
		}
	}
	return true;
}

// Stencil values or depths into the guest's memory, through the pixel transfer
bool store_values(Context *c, float *values, int w, int h, uint32 format, uint32 type, uint32 addr)
{
	const gl_image::Store st = pack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (!readable_at(addr, l.skip, l.bytes))
		return false;
	uint8 *dst = host_addr(addr + (uint32)l.skip);
	if (format == GL_DEPTH_COMPONENT)
		gl_image::transfer_depth(c->a.transfer, values, (size_t)w * h);
	else
		gl_image::transfer_stencil(c->a.transfer, c->maps, values, (size_t)w * h);
	for (int y = 0; y < h; y++)
		gl_image::pack_value_row(values + (size_t)y * w, w, format, type, st.swap, st.lsb, l.bit0, dst + (size_t)y * l.row_bytes);
	return true;
}


// --- glPixelStore ---

static uint32 on_PixelStore(Context *c, int f, const Arg *a)
{
	// A float is rounded to the nearest integer
	const int32 v = f == F_glPixelStorei ? (int32)a[1].u : gl_image::to_int32(floor(a[1].d + 0.5));
	const bool on = f == F_glPixelStorei ? v != 0 : a[1].d != 0;
	ClientAttribs &ca = c->ca;
	const uint32 pname = a[0].u;
	switch (pname) {
	case GL_UNPACK_SWAP_BYTES: ca.unpack_swap = on; return 0;
	case GL_UNPACK_LSB_FIRST: ca.unpack_lsb = on; return 0;
	case GL_PACK_SWAP_BYTES: ca.pack_swap = on; return 0;
	case GL_PACK_LSB_FIRST: ca.pack_lsb = on; return 0;
	case GL_UNPACK_ALIGNMENT: case GL_PACK_ALIGNMENT:
		if (v != 1 && v != 2 && v != 4 && v != 8)
			set_error(c, GL_INVALID_VALUE);
		else
			(pname == GL_UNPACK_ALIGNMENT ? ca.unpack_alignment : ca.pack_alignment) = v;
		return 0;
	case GL_UNPACK_ROW_LENGTH: case GL_UNPACK_SKIP_ROWS: case GL_UNPACK_SKIP_PIXELS:
	case GL_PACK_ROW_LENGTH: case GL_PACK_SKIP_ROWS: case GL_PACK_SKIP_PIXELS:
		if (v < 0) {
			set_error(c, GL_INVALID_VALUE);
			return 0;
		}
		break;
	// OpenGL 1.2's, for 3D images (gl_texture3d.cpp)
	case GL_UNPACK_IMAGE_HEIGHT: ca.unpack_image_height = v; return 0;
	case GL_UNPACK_SKIP_IMAGES: ca.unpack_skip_images = v; return 0;
	case GL_PACK_IMAGE_HEIGHT: ca.pack_image_height = v; return 0;
	case GL_PACK_SKIP_IMAGES: ca.pack_skip_images = v; return 0;
	default:
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	switch (pname) {
	case GL_UNPACK_ROW_LENGTH: ca.unpack_row_length = v; break;
	case GL_UNPACK_SKIP_ROWS: ca.unpack_skip_rows = v; break;
	case GL_UNPACK_SKIP_PIXELS: ca.unpack_skip_pixels = v; break;
	case GL_PACK_ROW_LENGTH: ca.pack_row_length = v; break;
	case GL_PACK_SKIP_ROWS: ca.pack_skip_rows = v; break;
	case GL_PACK_SKIP_PIXELS: ca.pack_skip_pixels = v; break;
	}
	return 0;
}


// --- glPixelTransfer and glPixelMap ---

static uint32 on_PixelTransfer(Context *c, int f, const Arg *a)
{
	const double v = f == F_glPixelTransferf ? a[1].d : (double)(int32)a[1].u;
	gl_image::Transfer &t = c->a.transfer;
	switch (a[0].u) {
	case px::MAP_COLOR: t.map_color = v != 0; break;
	case px::MAP_STENCIL: t.map_stencil = v != 0; break;
	case px::INDEX_SHIFT: t.index_shift = gl_image::to_int32(floor(v + 0.5)); break;
	case px::INDEX_OFFSET: t.index_offset = gl_image::to_int32(floor(v + 0.5)); break;
	case px::RED_SCALE: t.scale[0] = (float)v; break;
	case px::GREEN_SCALE: t.scale[1] = (float)v; break;
	case px::BLUE_SCALE: t.scale[2] = (float)v; break;
	case px::ALPHA_SCALE: t.scale[3] = (float)v; break;
	case px::RED_BIAS: t.bias[0] = (float)v; break;
	case px::GREEN_BIAS: t.bias[1] = (float)v; break;
	case px::BLUE_BIAS: t.bias[2] = (float)v; break;
	case px::ALPHA_BIAS: t.bias[3] = (float)v; break;
	case px::DEPTH_SCALE: t.depth_scale = (float)v; break;
	case px::DEPTH_BIAS: t.depth_bias = (float)v; break;
	default: {
		// The imaging subset's: four scales and then four biases, after
		// convolution and after the colour matrix
		const uint32 pname = a[0].u;
		gl_imaging::Modes &m = c->a.img;
		if (pname >= gl_imaging::POST_CONVOLUTION_RED_SCALE && pname <= gl_imaging::POST_CONVOLUTION_ALPHA_BIAS) {
			const int k = (int)(pname - gl_imaging::POST_CONVOLUTION_RED_SCALE);
			(k < 4 ? m.post_convolution_scale : m.post_convolution_bias)[k & 3] = (float)v;
		} else if (pname >= gl_imaging::POST_COLOR_MATRIX_RED_SCALE && pname <= gl_imaging::POST_COLOR_MATRIX_ALPHA_BIAS) {
			const int k = (int)(pname - gl_imaging::POST_COLOR_MATRIX_RED_SCALE);
			(k < 4 ? m.post_matrix_scale : m.post_matrix_bias)[k & 3] = (float)v;
		} else
			set_error(c, GL_INVALID_ENUM);
		break;
	}
	}
	return 0;
}

// A map's index, or -1 for a name that is no map
static int map_index(uint32 name)
{
	return name >= px::PIXEL_MAP_I_TO_I && name <= px::PIXEL_MAP_A_TO_A ? (int)(name - px::PIXEL_MAP_I_TO_I) : -1;
}

// The two maps of integers: index to index and stencil to stencil
static bool integer_map(int k)
{
	return k == gl_image::MAP_I_TO_I || k == gl_image::MAP_S_TO_S;
}

// glPixelMapfv, uiv and usv. The maps that an index looks up have a power
// of two as their size. Colours are kept as floats 0 to 1 (an unsigned
// integer's whole range is 0 to 1), indices and stencil values as integers
// (a float loses its fraction).
static uint32 on_PixelMap(Context *c, int f, const Arg *a)
{
	const int k = map_index(a[0].u);
	const int32 size = (int32)a[1].u;
	if (k < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (size < 1 || size > gl_image::MAX_MAP || (k < gl_image::MAP_R_TO_R && (size & (size - 1)))) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	const int bytes = f == F_glPixelMapusv ? 2 : 4;
	if (a[2].u == 0 || !readable(a[2].u, size * bytes))
		return 0;
	const uint8 *p = host_addr(a[2].u);
	gl_image::Map &m = c->maps.map[k];
	m.size = size;
	for (int i = 0; i < size; i++, p += bytes) {
		if (f == F_glPixelMapfv) {
			const float v = bef(p);
			m.f[i] = gl_image::clamp01(v);		// NaN gives 0
			m.i[i] = gl_image::to_int32(v);
		} else {
			const uint32 v = bytes == 2 ? be16(p) : be32(p);
			m.f[i] = bytes == 2 ? (float)v / 65535.0f : (float)v / 4294967296.0f;
			m.i[i] = (int32)v;
		}
	}
	return 0;
}

static uint32 on_GetPixelMap(Context *c, int f, const Arg *a)
{
	const int k = map_index(a[0].u);
	if (k < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const gl_image::Map &m = c->maps.map[k];
	const int bytes = f == F_glGetPixelMapusv ? 2 : 4;
	if (a[1].u == 0 || !readable(a[1].u, m.size * bytes))
		return 0;
	for (int i = 0; i < m.size; i++) {
		const uint32 at = a[1].u + i * bytes;
		if (f == F_glGetPixelMapfv)
			write_float(at, integer_map(k) ? (float)m.i[i] : m.f[i]);
		else if (f == F_glGetPixelMapuiv) {
			// In single precision, as Apple's: 0.6 comes back as 0x99999a00
			const float scaled = m.f[i] * 4294967296.0f;
			WriteMacInt32(at, integer_map(k) ? (uint32)m.i[i] : scaled >= 4294967296.0f ? 0xffffffffu : (uint32)scaled);
		} else
			WriteMacInt16(at, integer_map(k) ? (uint16)m.i[i] : (uint16)(m.f[i] * 65535.0f));
	}
	return 0;
}


// --- Stipples ---

// A 32 by 32 bitmap under the pixel storage 'st': where it starts from
// 'addr' and what a row is. False if the memory is not the guest's.
static bool stipple_layout(const gl_image::Store &st, uint32 addr, gl_image::Layout &l)
{
	l = gl_image::layout(st, 32, 32, GL_COLOR_INDEX, px::BITMAP);
	return addr != 0 && readable_at(addr, l.skip, l.bytes);
}

// glPolygonStipple: kept as 32 rows of 4 bytes, the left bit the most significant
static uint32 on_PolygonStipple(Context *c, int, const Arg *a)
{
	const gl_image::Store st = unpack_store(c->ca);
	gl_image::Layout l;
	if (!stipple_layout(st, a[0].u, l))
		return 0;
	const uint8 *src = host_addr(a[0].u + (uint32)l.skip);
	float bits[32];
	for (int y = 0; y < 32; y++) {
		gl_image::unpack_value_row(src + (size_t)y * l.row_bytes, 32, GL_COLOR_INDEX, px::BITMAP, false, st.lsb, l.bit0, bits);
		gl_image::pack_value_row(bits, 32, GL_COLOR_INDEX, px::BITMAP, false, false, 0, c->a.stipple + 4 * y);
	}
	c->a.stipple_set = true;
	return 0;
}

// glGetPolygonStipple: 32 rows of 32 bits, packed as glPixelStore says (6.1.5)
static uint32 on_GetPolygonStipple(Context *c, int, const Arg *a)
{
	const gl_image::Store st = pack_store(c->ca);
	gl_image::Layout l;
	if (!stipple_layout(st, a[0].u, l))
		return 0;
	uint8 *dst = host_addr(a[0].u + (uint32)l.skip);
	float bits[32];
	for (int y = 0; y < 32; y++) {
		for (int x = 0; x < 32; x++)
			bits[x] = c->a.stipple_set ? (float)((c->a.stipple[4 * y + x / 8] >> (7 - x % 8)) & 1) : 1.0f;
		gl_image::pack_value_row(bits, 32, GL_COLOR_INDEX, px::BITMAP, false, st.lsb, l.bit0, dst + (size_t)y * l.row_bytes);
	}
	return 0;
}

static uint32 on_LineStipple(Context *c, int, const Arg *a)
{
	const int32 factor = (int32)a[0].u;
	c->a.line_repeat = factor < 1 ? 1 : factor > 256 ? 256 : factor;		// 3.4.2
	c->a.line_pattern = (uint16)a[1].u;
	return 0;
}


const CallEntry pixelio_calls[] = {
	{F_glPixelStorei, on_PixelStore},
	{F_glPixelStoref, on_PixelStore},
	{F_glPixelTransferf, on_PixelTransfer},
	{F_glPixelTransferi, on_PixelTransfer},
	{F_glPixelMapfv, on_PixelMap},
	{F_glPixelMapuiv, on_PixelMap},
	{F_glPixelMapusv, on_PixelMap},
	{F_glGetPixelMapfv, on_GetPixelMap},
	{F_glGetPixelMapuiv, on_GetPixelMap},
	{F_glGetPixelMapusv, on_GetPixelMap},
	{F_glPolygonStipple, on_PolygonStipple},
	{F_glGetPolygonStipple, on_GetPolygonStipple},
	{F_glLineStipple, on_LineStipple},
	{-1, NULL}
};

}	// namespace gl
