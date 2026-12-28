/*
 *  gl_imaging.cpp - The imaging subset's calls: colour tables, convolution filters, histogram, minimum and maximum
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
 *  The calls of OpenGL 1.2.1's imaging subset (GL_ARB_imaging) that define
 *  and query its objects, to sections 3.6.3 and 6.1.6 to 6.1.10. What the
 *  objects do to an image is gl_imaging.h's, and gl_pixelio.cpp's
 *  transfer_image() is where every image meets it.
 *
 *  Apple's OpenGL 1.2.4 exports these calls and does nothing in them, so
 *  there is nothing of Apple's to match: where the specification leaves a
 *  choice, the comment at the place says which was taken.
 *
 *  - The data of a table or a filter is read as glDrawPixels reads an
 *    image, as far as the colours it holds: it does not go through the
 *    pixel transfer (3.6.3: processing stops once the pixel is red, green,
 *    blue and alpha). Then come the table's or the filter's own scale and
 *    bias; a table clamps to 0 to 1, a filter does not.
 *  - The copies from the framebuffer take the read buffer's colours the
 *    same way, without the pixel transfer.
 *  - A query packs as glReadPixels does, without the pixel transfer, to
 *    the precision of the type asked for (gl_imaging.h's pack_query_row).
 *    The histogram's counts are returned as the numbers they are, held to
 *    what the type takes: scaling a count as a colour, which 6.1.9's
 *    reference to glGetTexImage would mean read to the letter, would make
 *    every count 0 or the type's greatest.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

using namespace gl_imaging;

// --- What the calls share ---

// The error of a format and type for an image of colours given to or asked
// of a table, filter, histogram or minimum and maximum: colour indices,
// stencil values, depths and bitmaps are GL_INVALID_ENUM (3.6.3, 6.1.4)
static uint32 color_image_error(uint32 format, uint32 type)
{
	if (!gl_image::components(format) || !gl_image::is_color(format) || type == GL_BITMAP)
		return GL_INVALID_ENUM;
	return image_error(format, type);
}

// The guest's w by h image as colours, not through the pixel transfer.
// False if the memory is not the guest's.
static bool read_image(Context *c, uint32 addr, int w, int h, uint32 format, uint32 type, std::vector<float> &rgba)
{
	const gl_image::Store st = unpack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (addr == 0 || !readable_at(addr, l.skip, l.bytes))
		return false;
	const uint8 *src = host_addr(addr + (uint32)l.skip);
	rgba.resize((size_t)w * h * 4);
	for (int y = 0; y < h; y++)
		gl_image::unpack_color_row(src + (size_t)y * l.row_bytes, w, format, type, st.swap, &rgba[(size_t)y * w * 4]);
	return true;
}

// w by h colours (four floats each) into the guest's memory as a query
// returns them
static void write_image(Context *c, const float *rgba, int w, int h, uint32 format, uint32 type, uint32 addr, bool counts)
{
	const gl_image::Store st = pack_store(c->ca);
	const gl_image::Layout l = gl_image::layout(st, w, h, format, type);
	if (w <= 0 || h <= 0 || addr == 0 || !readable_at(addr, l.skip, l.bytes))
		return;
	uint8 *dst = host_addr(addr + (uint32)l.skip);
	for (int y = 0; y < h; y++)
		pack_query_row(rgba + (size_t)y * w * 4, w, format, type, st.swap, counts, dst + (size_t)y * l.row_bytes);
}

// The read buffer's pixels as colours, not through the pixel transfer
static bool read_frame(Context *c, int x, int y, int w, int h, std::vector<float> &rgba)
{
	std::vector<uint8> inside;
	return w > 0 && h > 0 && read_colors(c, x, y, w, h, rgba, inside);
}

// n values for a glGet...Parameter call: floats as they are, or integers
// (enumerated values and sizes as they are; with 'unit', a colour's
// component scaled so that 1 is the greatest integer; else the nearest)
static void answer(uint32 addr, bool integers, const double *v, int n, bool unit = false)
{
	if (addr == 0 || !readable(addr, n * 4))
		return;
	for (int i = 0; i < n; i++) {
		if (!integers) {
			write_float(addr + 4 * i, (float)v[i]);
			continue;
		}
		double x = unit ? (4294967295.0 * v[i] - 1) * 0.5 : v[i];
		x = floor(x + 0.5);
		WriteMacInt32(addr + 4 * i, x >= 2147483647.0 ? 0x7fffffff : x <= -2147483648.0 ? 0x80000000u : (uint32)(int32)x);
	}
}

// Four values a glXParameterfv or iv call was given. An integer is the
// number it is; for a colour ('unit') it is scaled so that the greatest
// integer is 1 and the least -1 (3.6.5, Border Mode CONSTANT_BORDER).
static bool four_given(uint32 addr, bool integers, bool unit, float *v)
{
	if (addr == 0 || !readable(addr, 16))
		return false;
	const uint8 *p = host_addr(addr);
	for (int k = 0; k < 4; k++) {
		if (!integers)
			v[k] = bef(p + 4 * k);
		else {
			const int32 i = (int32)be32(p + 4 * k);
			v[k] = unit ? (float)((2.0 * i + 1) / 4294967295.0) : (float)i;
		}
	}
	return true;
}

static bool power_of_two_or_zero(int n)
{
	return n >= 0 && (n & (n - 1)) == 0;
}

// The sizes a table's, filter's or histogram's components are said to
// have, for the names from x_RED_SIZE on: red, green, blue, alpha,
// luminance, intensity
static double size_said(uint32 base, int which)
{
	const int k = kept(base);
	const bool lum = base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA, intensity = base == gl_imaging::INTENSITY;
	bool has;
	switch (which) {
	case 0: has = (k & 1) && !lum && !intensity; break;
	case 1: has = (k & 2) != 0; break;
	case 2: has = (k & 4) != 0; break;
	case 3: has = (k & 8) != 0; break;
	case 4: has = lum; break;
	default: has = intensity; break;
	}
	return has ? VALUE_BITS : 0;
}


// --- Colour tables (3.6.3, 6.1.7) ---

// A table name's number; 'proxy' says whether it is the proxy's. -1: none.
static int table_index(uint32 target, bool &proxy)
{
	proxy = target >= PROXY_COLOR_TABLE && target <= PROXY_POST_COLOR_MATRIX_COLOR_TABLE;
	if (proxy)
		return (int)(target - PROXY_COLOR_TABLE);
	return target >= COLOR_TABLE && target <= POST_COLOR_MATRIX_COLOR_TABLE ? (int)(target - COLOR_TABLE) : -1;
}

// Colours through a table's scale and bias, clamped, into its entries from 'start'
static void fill_table(Context *c, int ti, int start, int count, const float *rgba)
{
	Table &t = c->img.table[ti];
	const float *scale = c->a.img.table_scale[ti], *bias = c->a.img.table_bias[ti];
	for (int i = 0; i < count; i++)
		for (int k = 0; k < 4; k++)
			t.v[(size_t)(start + i) * 4 + k] = clamp01(rgba[i * 4 + k] * scale[k] + bias[k]);
}

// What glColorTable and glCopyColorTable have in common: the errors of the
// target, the format and the width, and the proxy's answer. True if the
// table itself is to be made, with 'ti' its number.
static bool new_table(Context *c, uint32 target, uint32 internal, int width, int &ti)
{
	bool proxy;
	ti = table_index(target, proxy);
	if (ti < 0 || base_of(internal) == 0) {
		set_error(c, GL_INVALID_ENUM);
		return false;
	}
	if (!power_of_two_or_zero(width)) {
		set_error(c, GL_INVALID_VALUE);
		return false;
	}
	const bool big = width > MAX_TABLE_WIDTH;
	if (proxy) {
		// A proxy says whether the table could be made: its format and width, or zeros
		Table &p = c->img.proxy_table[ti];
		p.internal = big ? 0 : internal;
		p.base = big ? 0 : base_of(internal);
		p.width = big ? 0 : width;
		return false;
	}
	if (big) {
		set_error(c, TABLE_TOO_LARGE);
		return false;
	}
	return true;
}

static void set_table(Context *c, int ti, uint32 internal, int width, const float *rgba)
{
	Table &t = c->img.table[ti];
	t.internal = internal;
	t.base = base_of(internal);
	t.width = width;
	t.v.assign((size_t)width * 4, 0.0f);
	if (rgba)
		fill_table(c, ti, 0, width, rgba);
}

static uint32 on_ColorTable(Context *c, int, const Arg *a)
{
	const uint32 target = a[0].u, internal = a[1].u, format = a[3].u, type = a[4].u;
	const int width = (int32)a[2].u;
	bool proxy;
	if (table_index(target, proxy) >= 0 && base_of(internal))
		if (const uint32 e = color_image_error(format, type)) {
			set_error(c, e);
			return 0;
		}
	int ti;
	if (!new_table(c, target, internal, width, ti))
		return 0;
	std::vector<float> &rgba = c->colors;
	const bool given = width > 0 && read_image(c, a[5].u, width, 1, format, type, rgba);
	set_table(c, ti, internal, width, given ? &rgba[0] : NULL);
	return 0;
}

static uint32 on_CopyColorTable(Context *c, int, const Arg *a)
{
	const int width = (int32)a[4].u;
	int ti;
	if (!new_table(c, a[0].u, a[1].u, width, ti))
		return 0;
	std::vector<float> &rgba = c->colors;
	const bool given = read_frame(c, (int32)a[2].u, (int32)a[3].u, width, 1, rgba);
	set_table(c, ti, a[1].u, width, given ? &rgba[0] : NULL);
	return 0;
}

// glColorSubTable and glCopyColorSubTable: entries start to start + count
// of a table as it is; past its end is GL_INVALID_VALUE
static uint32 on_ColorSubTable(Context *c, int f, const Arg *a)
{
	bool proxy;
	const int ti = table_index(a[0].u, proxy);
	const bool copy = f == F_glCopyColorSubTable;
	const int start = (int32)a[1].u, count = (int32)a[copy ? 4 : 2].u;
	if (ti < 0 || proxy) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!copy)
		if (const uint32 e = color_image_error(a[3].u, a[4].u)) {
			set_error(c, e);
			return 0;
		}
	if (start < 0 || count < 0 || (int64)start + count > c->img.table[ti].width) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	if (count == 0)
		return 0;
	std::vector<float> &rgba = c->colors;
	if (copy ? read_frame(c, (int32)a[2].u, (int32)a[3].u, count, 1, rgba) : read_image(c, a[5].u, count, 1, a[3].u, a[4].u, rgba))
		fill_table(c, ti, start, count, &rgba[0]);
	return 0;
}

static uint32 on_ColorTableParameter(Context *c, int f, const Arg *a)
{
	bool proxy;
	const int ti = table_index(a[0].u, proxy);
	if (ti < 0 || proxy || (a[1].u != COLOR_TABLE_SCALE && a[1].u != COLOR_TABLE_BIAS)) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	four_given(a[2].u, f == F_glColorTableParameteriv, false,
		a[1].u == COLOR_TABLE_SCALE ? c->a.img.table_scale[ti] : c->a.img.table_bias[ti]);
	return 0;
}

static uint32 on_GetColorTable(Context *c, int, const Arg *a)
{
	bool proxy;
	const int ti = table_index(a[0].u, proxy);
	if (ti < 0 || proxy) {				// A proxy has no image (3.6.3)
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (const uint32 e = color_image_error(a[1].u, a[2].u)) {
		set_error(c, e);
		return 0;
	}
	const Table &t = c->img.table[ti];
	std::vector<float> rgba((size_t)t.width * 4);
	for (int i = 0; i < t.width; i++)
		returned(t.base, &t.v[(size_t)i * 4], &rgba[(size_t)i * 4]);
	write_image(c, rgba.data(), t.width, 1, a[1].u, a[2].u, a[3].u, false);
	return 0;
}

static uint32 on_GetColorTableParameter(Context *c, int f, const Arg *a)
{
	bool proxy;
	const int ti = table_index(a[0].u, proxy);
	const uint32 pname = a[1].u;
	const bool integers = f == F_glGetColorTableParameteriv;
	if (ti < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const Table &t = proxy ? c->img.proxy_table[ti] : c->img.table[ti];
	double v[4];
	if ((pname == COLOR_TABLE_SCALE || pname == COLOR_TABLE_BIAS) && !proxy) {
		const float *p = pname == COLOR_TABLE_SCALE ? c->a.img.table_scale[ti] : c->a.img.table_bias[ti];
		for (int k = 0; k < 4; k++)
			v[k] = p[k];
		answer(a[2].u, integers, v, 4);
		return 0;
	}
	if (pname == COLOR_TABLE_FORMAT)
		v[0] = t.internal;
	else if (pname == COLOR_TABLE_WIDTH)
		v[0] = t.width;
	else if (pname >= COLOR_TABLE_RED_SIZE && pname <= COLOR_TABLE_INTENSITY_SIZE)
		v[0] = t.width ? size_said(t.base, (int)(pname - COLOR_TABLE_RED_SIZE)) : 0;
	else {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	answer(a[2].u, integers, v, 1);
	return 0;
}


// --- Convolution filters (3.6.3, 6.1.8) ---

static int filter_index(uint32 target)
{
	return target >= CONVOLUTION_1D && target <= SEPARABLE_2D ? (int)(target - CONVOLUTION_1D) : -1;
}

// What defining a filter may get wrong: the target ('want'), the format
// and the size. An error, or 0.
static uint32 filter_error(uint32 target, uint32 want, uint32 internal, int w, int h)
{
	if (target != want || base_of(internal) == 0)
		return GL_INVALID_ENUM;
	if (w < 0 || w > MAX_FILTER_SIZE || h < 0 || h > MAX_FILTER_SIZE)
		return GL_INVALID_VALUE;
	return 0;
}

// Colours through a filter's scale and bias, not clamped, as n entries
static void fill_filter(Context *c, int fi, const float *rgba, int n, std::vector<float> &v)
{
	const float *scale = c->a.img.filter_scale[fi], *bias = c->a.img.filter_bias[fi];
	v.assign((size_t)n * 4, 0.0f);
	if (rgba)
		for (int i = 0; i < n * 4; i++)
			v[i] = rgba[i] * scale[i & 3] + bias[i & 3];
}

static void set_filter(Context *c, int fi, uint32 internal, int w, int h, const float *rgba)
{
	Filter &f = c->img.filter[fi];
	f.internal = internal;
	f.base = base_of(internal);
	f.w = w;
	f.h = h;
	fill_filter(c, fi, rgba, w * h, f.v);
}

// glConvolutionFilter1D and 2D
static uint32 on_ConvolutionFilter(Context *c, int f, const Arg *a)
{
	const bool two = f == F_glConvolutionFilter2D;
	const int w = (int32)a[2].u, h = two ? (int32)a[3].u : 1;
	const uint32 format = a[two ? 4 : 3].u, type = a[two ? 5 : 4].u, data = a[two ? 6 : 5].u;
	uint32 e = filter_error(a[0].u, two ? CONVOLUTION_2D : CONVOLUTION_1D, a[1].u, w, h);
	if (!e)
		e = color_image_error(format, type);
	if (e) {
		set_error(c, e);
		return 0;
	}
	std::vector<float> &rgba = c->colors;
	const bool given = w > 0 && h > 0 && read_image(c, data, w, h, format, type, rgba);
	set_filter(c, two ? FILTER_2D : FILTER_1D, a[1].u, w, h, given ? &rgba[0] : NULL);
	return 0;
}

// glCopyConvolutionFilter1D and 2D
static uint32 on_CopyConvolutionFilter(Context *c, int f, const Arg *a)
{
	const bool two = f == F_glCopyConvolutionFilter2D;
	const int w = (int32)a[4].u, h = two ? (int32)a[5].u : 1;
	if (const uint32 e = filter_error(a[0].u, two ? CONVOLUTION_2D : CONVOLUTION_1D, a[1].u, w, h)) {
		set_error(c, e);
		return 0;
	}
	std::vector<float> &rgba = c->colors;
	const bool given = read_frame(c, (int32)a[2].u, (int32)a[3].u, w, h, rgba);
	set_filter(c, two ? FILTER_2D : FILTER_1D, a[1].u, w, h, given ? &rgba[0] : NULL);
	return 0;
}

// glSeparableFilter2D: a row of w and a column of h, each read as a 1D image
static uint32 on_SeparableFilter(Context *c, int, const Arg *a)
{
	const int w = (int32)a[2].u, h = (int32)a[3].u;
	const uint32 format = a[4].u, type = a[5].u;
	uint32 e = filter_error(a[0].u, SEPARABLE_2D, a[1].u, w, h);
	if (!e)
		e = color_image_error(format, type);
	if (e) {
		set_error(c, e);
		return 0;
	}
	Filter &f = c->img.filter[FILTER_SEPARABLE];
	f.internal = a[1].u;
	f.base = base_of(a[1].u);
	f.w = w;
	f.h = h;
	std::vector<float> &rgba = c->colors;
	bool given = w > 0 && read_image(c, a[6].u, w, 1, format, type, rgba);
	fill_filter(c, FILTER_SEPARABLE, given ? &rgba[0] : NULL, w, f.row);
	given = h > 0 && read_image(c, a[7].u, h, 1, format, type, rgba);
	fill_filter(c, FILTER_SEPARABLE, given ? &rgba[0] : NULL, h, f.column);
	return 0;
}

static bool border_mode(uint32 m)
{
	return m == REDUCE || m == CONSTANT_BORDER || m == REPLICATE_BORDER;
}

// glConvolutionParameterf and i take the border mode; fv and iv the scale,
// the bias and the border colour too
static uint32 on_ConvolutionParameter(Context *c, int f, const Arg *a)
{
	const int fi = filter_index(a[0].u);
	const uint32 pname = a[1].u;
	const bool vector = f == F_glConvolutionParameterfv || f == F_glConvolutionParameteriv;
	const bool integers = f == F_glConvolutionParameteri || f == F_glConvolutionParameteriv;
	gl_imaging::Modes &m = c->a.img;
	if (fi < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (pname == CONVOLUTION_BORDER_MODE) {
		uint32 mode;
		if (!vector)
			mode = integers ? a[2].u : (uint32)a[2].d;
		else if (a[2].u == 0 || !readable(a[2].u, 4))
			return 0;
		else
			mode = integers ? ReadMacInt32(a[2].u) : (uint32)bef(host_addr(a[2].u));
		if (border_mode(mode))
			m.border_mode[fi] = mode;
		else
			set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!vector || (pname != CONVOLUTION_FILTER_SCALE && pname != CONVOLUTION_FILTER_BIAS && pname != CONVOLUTION_BORDER_COLOR)) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	four_given(a[2].u, integers, pname == CONVOLUTION_BORDER_COLOR,
		pname == CONVOLUTION_FILTER_SCALE ? m.filter_scale[fi] : pname == CONVOLUTION_FILTER_BIAS ? m.filter_bias[fi] : m.border_color[fi]);
	return 0;
}

// n of a filter's entries as the colours a query returns
static void filter_colors(uint32 base, const std::vector<float> &v, int n, std::vector<float> &rgba)
{
	rgba.resize((size_t)n * 4);
	for (int i = 0; i < n; i++)
		returned(base, &v[(size_t)i * 4], &rgba[(size_t)i * 4]);
}

static uint32 on_GetConvolutionFilter(Context *c, int, const Arg *a)
{
	if (a[0].u != CONVOLUTION_1D && a[0].u != CONVOLUTION_2D) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (const uint32 e = color_image_error(a[1].u, a[2].u)) {
		set_error(c, e);
		return 0;
	}
	const Filter &f = c->img.filter[filter_index(a[0].u)];
	std::vector<float> rgba;
	filter_colors(f.base, f.v, f.w * f.h, rgba);
	write_image(c, rgba.data(), f.w, f.h, a[1].u, a[2].u, a[3].u, false);
	return 0;
}

// glGetSeparableFilter: the row and the column; 'span' is not used (6.1.8)
static uint32 on_GetSeparableFilter(Context *c, int, const Arg *a)
{
	if (a[0].u != SEPARABLE_2D) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (const uint32 e = color_image_error(a[1].u, a[2].u)) {
		set_error(c, e);
		return 0;
	}
	const Filter &f = c->img.filter[FILTER_SEPARABLE];
	std::vector<float> rgba;
	filter_colors(f.base, f.row, f.w, rgba);
	write_image(c, rgba.data(), f.w, 1, a[1].u, a[2].u, a[3].u, false);
	filter_colors(f.base, f.column, f.h, rgba);
	write_image(c, rgba.data(), f.h, 1, a[1].u, a[2].u, a[4].u, false);
	return 0;
}

static uint32 on_GetConvolutionParameter(Context *c, int f, const Arg *a)
{
	const int fi = filter_index(a[0].u);
	const uint32 pname = a[1].u;
	const bool integers = f == F_glGetConvolutionParameteriv;
	if (fi < 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const gl_imaging::Modes &m = c->a.img;
	const Filter &fl = c->img.filter[fi];
	double v[4];
	const float *four = pname == CONVOLUTION_BORDER_COLOR ? m.border_color[fi] : pname == CONVOLUTION_FILTER_SCALE ? m.filter_scale[fi]
		: pname == CONVOLUTION_FILTER_BIAS ? m.filter_bias[fi] : NULL;
	if (four) {
		for (int k = 0; k < 4; k++)
			v[k] = four[k];
		answer(a[2].u, integers, v, 4, pname == CONVOLUTION_BORDER_COLOR);
		return 0;
	}
	switch (pname) {
	case CONVOLUTION_BORDER_MODE: v[0] = m.border_mode[fi]; break;
	case CONVOLUTION_FORMAT: v[0] = fl.internal; break;
	case CONVOLUTION_WIDTH: v[0] = fl.w; break;
	case MAX_CONVOLUTION_WIDTH: v[0] = MAX_FILTER_SIZE; break;
	// The 1D filter has no height to ask about
	case CONVOLUTION_HEIGHT: case MAX_CONVOLUTION_HEIGHT:
		if (fi != FILTER_1D) {
			v[0] = pname == CONVOLUTION_HEIGHT ? fl.h : MAX_FILTER_SIZE;
			break;
		}
		// Falls through
	default:
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	answer(a[2].u, integers, v, 1);
	return 0;
}


// --- The histogram and the minimum and maximum (3.6.3, 6.1.9, 6.1.10) ---

// The base format of an internal format these two take: a table's, but no intensity
static uint32 counted_base(uint32 internal)
{
	const uint32 base = base_of(internal);
	return base == gl_imaging::INTENSITY ? 0 : base;
}

static uint32 on_Histogram(Context *c, int, const Arg *a)
{
	const uint32 target = a[0].u, internal = a[2].u;
	const int width = (int32)a[1].u;
	if ((target != HISTOGRAM && target != PROXY_HISTOGRAM) || counted_base(internal) == 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (!power_of_two_or_zero(width)) {
		set_error(c, GL_INVALID_VALUE);
		return 0;
	}
	const bool big = width > MAX_TABLE_WIDTH;
	if (target == PROXY_HISTOGRAM) {
		Histogram &p = c->img.proxy_histogram;
		p.internal = big ? 0 : internal;
		p.base = big ? 0 : counted_base(internal);
		p.width = big ? 0 : width;
		return 0;
	}
	if (big) {
		set_error(c, TABLE_TOO_LARGE);
		return 0;
	}
	Histogram &hg = c->img.histogram;
	hg.internal = internal;
	hg.base = counted_base(internal);
	hg.width = width;
	hg.sink = a[3].u != 0;
	hg.count.assign((size_t)width * 4, 0);
	return 0;
}

static uint32 on_ResetHistogram(Context *c, int, const Arg *a)
{
	if (a[0].u != HISTOGRAM) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	Histogram &hg = c->img.histogram;
	hg.count.assign(hg.count.size(), 0);
	return 0;
}

static uint32 on_GetHistogram(Context *c, int, const Arg *a)
{
	if (a[0].u != HISTOGRAM) {			// The proxy has no counts
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (const uint32 e = color_image_error(a[2].u, a[3].u)) {
		set_error(c, e);
		return 0;
	}
	Histogram &hg = c->img.histogram;
	std::vector<float> rgba((size_t)hg.width * 4);
	for (int i = 0; i < hg.width; i++) {
		float entry[4];
		for (int k = 0; k < 4; k++)
			entry[k] = (float)hg.count[(size_t)i * 4 + k];
		returned(hg.base, entry, &rgba[(size_t)i * 4]);
	}
	write_image(c, rgba.data(), hg.width, 1, a[2].u, a[3].u, a[4].u, true);
	if (a[1].u)							// Every count, returned or not
		hg.count.assign(hg.count.size(), 0);
	return 0;
}

static uint32 on_GetHistogramParameter(Context *c, int f, const Arg *a)
{
	const uint32 target = a[0].u, pname = a[1].u;
	if (target != HISTOGRAM && target != PROXY_HISTOGRAM) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const Histogram &hg = target == HISTOGRAM ? c->img.histogram : c->img.proxy_histogram;
	double v;
	if (pname == HISTOGRAM_WIDTH)
		v = hg.width;
	else if (pname == HISTOGRAM_FORMAT)
		v = hg.internal;
	else if (pname >= HISTOGRAM_RED_SIZE && pname <= HISTOGRAM_LUMINANCE_SIZE)
		v = hg.width ? size_said(hg.base, (int)(pname - HISTOGRAM_RED_SIZE)) : 0;
	else if (pname == HISTOGRAM_SINK && target == HISTOGRAM)
		v = hg.sink;
	else {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	answer(a[2].u, f == F_glGetHistogramParameteriv, &v, 1);
	return 0;
}

static uint32 on_Minmax(Context *c, int, const Arg *a)
{
	if (a[0].u != MINMAX || counted_base(a[1].u) == 0) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	Minmax &mm = c->img.minmax;
	mm.internal = a[1].u;
	mm.base = counted_base(a[1].u);
	mm.sink = a[2].u != 0;
	mm.reset();
	return 0;
}

static uint32 on_ResetMinmax(Context *c, int, const Arg *a)
{
	if (a[0].u != MINMAX)
		set_error(c, GL_INVALID_ENUM);
	else
		c->img.minmax.reset();
	return 0;
}

// glGetMinmax: two pixels, the least and then the most
static uint32 on_GetMinmax(Context *c, int, const Arg *a)
{
	if (a[0].u != MINMAX) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	if (const uint32 e = color_image_error(a[2].u, a[3].u)) {
		set_error(c, e);
		return 0;
	}
	Minmax &mm = c->img.minmax;
	float rgba[8];
	returned(mm.base, mm.least, rgba);
	returned(mm.base, mm.most, rgba + 4);
	write_image(c, rgba, 2, 1, a[2].u, a[3].u, a[4].u, false);
	if (a[1].u)
		mm.reset();
	return 0;
}

static uint32 on_GetMinmaxParameter(Context *c, int f, const Arg *a)
{
	const Minmax &mm = c->img.minmax;
	if (a[0].u != MINMAX || (a[1].u != MINMAX_FORMAT && a[1].u != MINMAX_SINK)) {
		set_error(c, GL_INVALID_ENUM);
		return 0;
	}
	const double v = a[1].u == MINMAX_FORMAT ? (double)mm.internal : (double)mm.sink;
	answer(a[2].u, f == F_glGetMinmaxParameteriv, &v, 1);
	return 0;
}


const CallEntry imaging_calls[] = {
	{F_glColorTable, on_ColorTable},
	{F_glCopyColorTable, on_CopyColorTable},
	{F_glColorSubTable, on_ColorSubTable},
	{F_glCopyColorSubTable, on_ColorSubTable},
	{F_glColorTableParameterfv, on_ColorTableParameter},
	{F_glColorTableParameteriv, on_ColorTableParameter},
	{F_glGetColorTable, on_GetColorTable},
	{F_glGetColorTableParameterfv, on_GetColorTableParameter},
	{F_glGetColorTableParameteriv, on_GetColorTableParameter},
	{F_glConvolutionFilter1D, on_ConvolutionFilter},
	{F_glConvolutionFilter2D, on_ConvolutionFilter},
	{F_glCopyConvolutionFilter1D, on_CopyConvolutionFilter},
	{F_glCopyConvolutionFilter2D, on_CopyConvolutionFilter},
	{F_glSeparableFilter2D, on_SeparableFilter},
	{F_glConvolutionParameterf, on_ConvolutionParameter},
	{F_glConvolutionParameterfv, on_ConvolutionParameter},
	{F_glConvolutionParameteri, on_ConvolutionParameter},
	{F_glConvolutionParameteriv, on_ConvolutionParameter},
	{F_glGetConvolutionFilter, on_GetConvolutionFilter},
	{F_glGetSeparableFilter, on_GetSeparableFilter},
	{F_glGetConvolutionParameterfv, on_GetConvolutionParameter},
	{F_glGetConvolutionParameteriv, on_GetConvolutionParameter},
	{F_glHistogram, on_Histogram},
	{F_glResetHistogram, on_ResetHistogram},
	{F_glGetHistogram, on_GetHistogram},
	{F_glGetHistogramParameterfv, on_GetHistogramParameter},
	{F_glGetHistogramParameteriv, on_GetHistogramParameter},
	{F_glMinmax, on_Minmax},
	{F_glResetMinmax, on_ResetMinmax},
	{F_glGetMinmax, on_GetMinmax},
	{F_glGetMinmaxParameterfv, on_GetMinmaxParameter},
	{F_glGetMinmaxParameteriv, on_GetMinmaxParameter},
	{-1, NULL}
};

}	// namespace gl
