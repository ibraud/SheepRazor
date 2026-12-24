/*
 *  gl_imaging.h - The imaging subset's pixel transfer stages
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
 *  OpenGL 1.2.1's imaging subset (GL_ARB_imaging), the part that is in the
 *  pixel transfer (3.6.3 and 3.6.5): the three colour tables, the
 *  convolution filters, the colour matrix, the histogram and the minimum
 *  and maximum. An image is four floats a pixel (red, green, blue, alpha),
 *  after glPixelTransfer's scale, bias and maps; run() takes it through the
 *  stages that are on, in the specification's order:
 *
 *      colour table, convolution (then its scale and bias), the table after
 *      convolution, the colour matrix (then its scale and bias), the table
 *      after the matrix, the histogram, the minimum and maximum.
 *
 *  Nothing is clamped between the stages; a table clamps what it looks up.
 *  Which stages are on is tested once an image, not once a pixel.
 *
 *  Tables, filters and the minimum and maximum keep floats; the histogram
 *  keeps 32-bit counts. All of them keep four values an entry whatever
 *  their format: red (or luminance, or intensity), green, blue and alpha.
 *
 *  Header only, and without access to guest memory, so that tests/opengl
 *  can check it alone.
 */

#ifndef GL_IMAGING_H
#define GL_IMAGING_H

#include "gl_image.h"

#include <float.h>
#include <vector>

namespace gl_imaging {

// OpenGL's numbers
enum {
	CONVOLUTION_1D = 0x8010, CONVOLUTION_2D, SEPARABLE_2D, CONVOLUTION_BORDER_MODE, CONVOLUTION_FILTER_SCALE,
	CONVOLUTION_FILTER_BIAS, REDUCE, CONVOLUTION_FORMAT, CONVOLUTION_WIDTH, CONVOLUTION_HEIGHT, MAX_CONVOLUTION_WIDTH,
	MAX_CONVOLUTION_HEIGHT, POST_CONVOLUTION_RED_SCALE, POST_CONVOLUTION_GREEN_SCALE, POST_CONVOLUTION_BLUE_SCALE,
	POST_CONVOLUTION_ALPHA_SCALE, POST_CONVOLUTION_RED_BIAS, POST_CONVOLUTION_GREEN_BIAS, POST_CONVOLUTION_BLUE_BIAS,
	POST_CONVOLUTION_ALPHA_BIAS, HISTOGRAM, PROXY_HISTOGRAM, HISTOGRAM_WIDTH, HISTOGRAM_FORMAT, HISTOGRAM_RED_SIZE,
	HISTOGRAM_GREEN_SIZE, HISTOGRAM_BLUE_SIZE, HISTOGRAM_ALPHA_SIZE, HISTOGRAM_LUMINANCE_SIZE, HISTOGRAM_SINK, MINMAX,
	MINMAX_FORMAT, MINMAX_SINK, TABLE_TOO_LARGE,
	COLOR_MATRIX = 0x80B1, COLOR_MATRIX_STACK_DEPTH, MAX_COLOR_MATRIX_STACK_DEPTH, POST_COLOR_MATRIX_RED_SCALE,
	POST_COLOR_MATRIX_GREEN_SCALE, POST_COLOR_MATRIX_BLUE_SCALE, POST_COLOR_MATRIX_ALPHA_SCALE,
	POST_COLOR_MATRIX_RED_BIAS, POST_COLOR_MATRIX_GREEN_BIAS, POST_COLOR_MATRIX_BLUE_BIAS, POST_COLOR_MATRIX_ALPHA_BIAS,
	COLOR_TABLE = 0x80D0, POST_CONVOLUTION_COLOR_TABLE, POST_COLOR_MATRIX_COLOR_TABLE, PROXY_COLOR_TABLE,
	PROXY_POST_CONVOLUTION_COLOR_TABLE, PROXY_POST_COLOR_MATRIX_COLOR_TABLE, COLOR_TABLE_SCALE, COLOR_TABLE_BIAS,
	COLOR_TABLE_FORMAT, COLOR_TABLE_WIDTH, COLOR_TABLE_RED_SIZE, COLOR_TABLE_GREEN_SIZE, COLOR_TABLE_BLUE_SIZE,
	COLOR_TABLE_ALPHA_SIZE, COLOR_TABLE_LUMINANCE_SIZE, COLOR_TABLE_INTENSITY_SIZE,
	CONSTANT_BORDER = 0x8151, REPLICATE_BORDER = 0x8153, CONVOLUTION_BORDER_COLOR = 0x8154,
	TRANSPOSE_COLOR_MATRIX = 0x84E6,		// ARB_transpose_matrix's
	MATRIX_MODE_COLOR = 0x1800,				// GL_COLOR as a matrix mode
	INTENSITY = 0x8049
};

// The limits, which are this implementation's to choose (the least OpenGL
// allows: tables and the histogram 32 entries, filters 3 by 3, the colour
// matrix stack 2 deep). Apple's library has none to take them from.
const int MAX_TABLE_WIDTH = 65536;			// A colour table's, and the histogram's
const int MAX_FILTER_SIZE = 11;				// GL_MAX_CONVOLUTION_WIDTH and _HEIGHT
const int COLOR_STACK_DEPTH = 10;			// GL_MAX_COLOR_MATRIX_STACK_DEPTH
const int VALUE_BITS = 32;					// What a component of a table, filter or histogram is said to have

enum { TABLE_COLOR, TABLE_POST_CONVOLUTION, TABLE_POST_COLOR_MATRIX, TABLES };
enum { FILTER_1D, FILTER_2D, FILTER_SEPARABLE, FILTERS };

// The stages glEnable turns on, a bit each in Modes::on
enum { ON_TABLE = 1, ON_FILTER = 8, ON_HISTOGRAM = 64, ON_MINMAX = 128 };	// ON_TABLE << table, ON_FILTER << filter

// The bit of a capability, or 0 for one that is none of these
inline uint32_t capability_bit(uint32_t cap)
{
	if (cap >= COLOR_TABLE && cap <= POST_COLOR_MATRIX_COLOR_TABLE)
		return ON_TABLE << (cap - COLOR_TABLE);
	if (cap >= CONVOLUTION_1D && cap <= SEPARABLE_2D)
		return ON_FILTER << (cap - CONVOLUTION_1D);
	return cap == HISTOGRAM ? ON_HISTOGRAM : cap == MINMAX ? ON_MINMAX : 0;
}

// The state that goes with the pixel attribute group (table 6.21 on): the
// enables, glPixelTransfer's scales and biases for after convolution and
// after the colour matrix, each table's scale and bias, each filter's
// scale, bias, border mode and border colour
struct Modes {
	uint32_t on = 0;
	float post_convolution_scale[4] = {1, 1, 1, 1}, post_convolution_bias[4] = {0, 0, 0, 0};
	float post_matrix_scale[4] = {1, 1, 1, 1}, post_matrix_bias[4] = {0, 0, 0, 0};
	float table_scale[TABLES][4], table_bias[TABLES][4];
	float filter_scale[FILTERS][4], filter_bias[FILTERS][4];
	uint32_t border_mode[FILTERS];
	float border_color[FILTERS][4];

	Modes()
	{
		for (int i = 0; i < TABLES; i++)
			for (int k = 0; k < 4; k++) {
				table_scale[i][k] = 1;
				table_bias[i][k] = 0;
			}
		for (int i = 0; i < FILTERS; i++) {
			border_mode[i] = REDUCE;
			for (int k = 0; k < 4; k++) {
				filter_scale[i][k] = 1;
				filter_bias[i][k] = 0;
				border_color[i][k] = 0;
			}
		}
	}

	// Whether the scale and bias after the colour matrix change nothing
	bool post_matrix_plain() const
	{
		for (int k = 0; k < 4; k++)
			if (post_matrix_scale[k] != 1 || post_matrix_bias[k] != 0)
				return false;
		return true;
	}
};

// The base format of an internal format a table, filter, histogram or
// minimum and maximum may have (tables 3.15 and 3.16), or 0: the numbers 1
// to 4 are none here
inline uint32_t base_of(uint32_t f)
{
	if (f == gl_image::ALPHA || (f >= 0x803B && f <= 0x803E)) return gl_image::ALPHA;
	if (f == gl_image::LUMINANCE || (f >= 0x803F && f <= 0x8042)) return gl_image::LUMINANCE;
	if (f == gl_image::LUMINANCE_ALPHA || (f >= 0x8043 && f <= 0x8048)) return gl_image::LUMINANCE_ALPHA;
	if (f >= 0x8049 && f <= 0x804D) return INTENSITY;
	if (f == gl_image::RGB || f == 0x2A10 || (f >= 0x804F && f <= 0x8054)) return gl_image::RGB;
	if (f == gl_image::RGBA || (f >= 0x8055 && f <= 0x805B)) return gl_image::RGBA;
	return 0;
}

// Which of an entry's four values a base format has: bit 0 red, luminance
// or intensity, bit 1 green, bit 2 blue, bit 3 alpha
inline int kept(uint32_t base)
{
	switch (base) {
	case gl_image::ALPHA: return 8;
	case gl_image::LUMINANCE: case INTENSITY: return 1;
	case gl_image::LUMINANCE_ALPHA: return 9;
	case gl_image::RGB: return 7;
	}
	return 15;
}

// For each of a pixel's red, green, blue and alpha, the value of a table's
// or filter's entry that it meets, or -1 where it goes by unchanged (table
// 3.17 for tables, 3.18 for filters: luminance meets red, green and blue,
// intensity all four)
inline const int *meets(uint32_t base)
{
	static const int alpha[4] = {-1, -1, -1, 3}, lum[4] = {0, 0, 0, -1}, lum_alpha[4] = {0, 0, 0, 3};
	static const int intensity[4] = {0, 0, 0, 0}, rgb[4] = {0, 1, 2, -1}, rgba[4] = {0, 1, 2, 3};
	switch (base) {
	case gl_image::ALPHA: return alpha;
	case gl_image::LUMINANCE: return lum;
	case gl_image::LUMINANCE_ALPHA: return lum_alpha;
	case INTENSITY: return intensity;
	case gl_image::RGB: return rgb;
	}
	return rgba;
}

// An entry as the colour a query returns (table 6.2): luminance or
// intensity is the red, what the format lacks is 0, and alpha 1
inline void returned(uint32_t base, const float *entry, float *c)
{
	const int k = kept(base);
	c[0] = k & 1 ? entry[0] : 0;
	c[1] = k & 2 ? entry[1] : 0;
	c[2] = k & 4 ? entry[2] : 0;
	c[3] = k & 8 ? entry[3] : 1;
}

struct Table {
	uint32_t internal = gl_image::RGBA, base = gl_image::RGBA;
	int width = 0;
	std::vector<float> v;			// width * 4
};

// A filter: 'v' is w * h * 4, the bottom row first (h is 1 for the 1D
// filter). The separable one keeps its row (w * 4) and its column (h * 4).
struct Filter {
	uint32_t internal = gl_image::RGBA, base = gl_image::RGBA;
	int w = 0, h = 0;
	std::vector<float> v, row, column;
};

struct Histogram {
	uint32_t internal = gl_image::RGBA, base = gl_image::RGBA;
	int width = 0;
	bool sink = false;
	std::vector<uint32_t> count;	// width * 4
};

struct Minmax {
	uint32_t internal = gl_image::RGBA, base = gl_image::RGBA;
	bool sink = false;
	float least[4], most[4];
	Minmax() { reset(); }
	// The least starts as the greatest value there is, the most as the least
	void reset()
	{
		for (int k = 0; k < 4; k++) {
			least[k] = FLT_MAX;
			most[k] = -FLT_MAX;
		}
	}
};

// What a context keeps that no attribute group has. A proxy has a width
// and a format and nothing else.
struct Objects {
	Table table[TABLES], proxy_table[TABLES];
	Filter filter[FILTERS];
	Histogram histogram, proxy_histogram;
	Minmax minmax;
};


// --- The stages ---

// Scale and bias without the clamp, then glPixelMap's colour maps where
// GL_MAP_COLOR is on, which clamp what they look up: the first two steps
// of 3.6.5 as they are when a later stage may want what is outside 0 to 1
inline void scale_bias_map(const gl_image::Transfer &t, const gl_image::Maps &maps, float *rgba, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++) {
			float c = rgba[k] * t.scale[k] + t.bias[k];
			if (t.map_color) {
				const gl_image::Map &m = maps.map[gl_image::MAP_R_TO_R + k];
				const int at = (int)(gl_image::clamp01(c) * (float)(m.size - 1) + 0.5f);
				c = m.f[at < m.size ? at : m.size - 1];
			}
			rgba[k] = c;
		}
}

inline void scale_bias(const float *scale, const float *bias, float *rgba, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++)
			rgba[k] = rgba[k] * scale[k] + bias[k];
}

// The entry a component 0 to 1 looks up in a table of 'width': clamped,
// times the width less one, the nearest (3.6.5, Color Table Lookup)
inline int entry_of(float c, int width)
{
	return (int)(gl_image::clamp01(c) * (float)(width - 1) + 0.5f);
}

// Colour table lookup. A table with no entries changes nothing.
inline void lookup(const Table &t, float *rgba, size_t pixels)
{
	if (t.width == 0)
		return;
	const int *slot = meets(t.base);
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++)
			if (slot[k] >= 0)
				rgba[k] = t.v[(size_t)entry_of(rgba[k], t.width) * 4 + slot[k]];
}

// Convolution (3.6.5) of the w by h image with a filter, which is the
// separable one where 'separable': each result is the sum over the filter
// of image pixel (i + n, j + m) times filter value (n, m). With GL_REDUCE
// the result is smaller by the filter's size less one each way; false
// (and no image) if that leaves nothing. With the other modes the filter
// is centred (the sum starts half its size back) and the image goes on
// past its edges as the border colour, or as its own edge pixels. A
// component the filter's format does not meet stays its own pixel's. A
// filter with no width or no height gives zeros.
inline bool convolve(const Filter &f, bool separable, uint32_t mode, const float *border, std::vector<float> &rgba,
	int &w, int &h, std::vector<float> &room)
{
	const int fw = f.w, fh = f.h;
	const int *slot = meets(f.base);
	if (fw == 0 || fh == 0) {
		for (size_t i = 0; i < (size_t)w * h; i++)
			for (int k = 0; k < 4; k++)
				if (slot[k] >= 0)
					rgba[i * 4 + k] = 0;
		return true;
	}
	const bool reduce = mode == REDUCE;
	const int ow = reduce ? w - fw + 1 : w, oh = reduce ? h - fh + 1 : h;
	if (ow <= 0 || oh <= 0) {
		w = h = 0;
		rgba.clear();
		return false;
	}
	const int x0 = reduce ? 0 : -(fw / 2), y0 = reduce ? 0 : -(fh / 2);
	room.resize((size_t)ow * oh * 4);
	const float *src = &rgba[0];
	for (int j = 0; j < oh; j++)
		for (int i = 0; i < ow; i++) {
			float sum[4] = {0, 0, 0, 0};
			for (int m = 0; m < fh; m++) {
				int y = j + m + y0;
				const bool out_y = y < 0 || y >= h;
				if (out_y)
					y = y < 0 ? 0 : h - 1;
				for (int n = 0; n < fw; n++) {
					int x = i + n + x0;
					const bool out = out_y || x < 0 || x >= w;
					if (x < 0 || x >= w)
						x = x < 0 ? 0 : w - 1;
					const float *p = out && mode == CONSTANT_BORDER ? border : src + ((size_t)y * w + x) * 4;
					if (separable) {
						const float *r = &f.row[(size_t)n * 4], *c = &f.column[(size_t)m * 4];
						for (int k = 0; k < 4; k++)
							if (slot[k] >= 0)
								sum[k] += p[k] * r[slot[k]] * c[slot[k]];
					} else {
						const float *v = &f.v[((size_t)m * fw + n) * 4];
						for (int k = 0; k < 4; k++)
							if (slot[k] >= 0)
								sum[k] += p[k] * v[slot[k]];
					}
				}
			}
			const float *own = src + ((size_t)j * w + i) * 4;
			float *d = &room[((size_t)j * ow + i) * 4];
			for (int k = 0; k < 4; k++)
				d[k] = slot[k] >= 0 ? sum[k] : own[k];
		}
	rgba.swap(room);
	w = ow;
	h = oh;
	return true;
}

// The colour matrix (16 values, a column after another, as OpenGL keeps a
// matrix) times each colour
inline void color_matrix(const float *m, float *rgba, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++, rgba += 4) {
		const float r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3];
		for (int k = 0; k < 4; k++)
			rgba[k] = m[k] * r + m[4 + k] * g + m[8 + k] * b + m[12 + k] * a;
	}
}

// The histogram: each component the format has counts one in the entry it
// looks up; luminance counts the red
inline void count(Histogram &hg, const float *rgba, size_t pixels)
{
	if (hg.width == 0)
		return;
	const int k0 = kept(hg.base);
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++)
			if (k0 & (1 << k))
				hg.count[(size_t)entry_of(rgba[k], hg.width) * 4 + k]++;
}

inline void least_most(Minmax &mm, const float *rgba, size_t pixels)
{
	const int k0 = kept(mm.base);
	for (size_t i = 0; i < pixels; i++, rgba += 4)
		for (int k = 0; k < 4; k++)
			if (k0 & (1 << k)) {
				if (rgba[k] < mm.least[k]) mm.least[k] = rgba[k];
				if (rgba[k] > mm.most[k]) mm.most[k] = rgba[k];
			}
}

// The filter a call's images go through: 'dims' is 1 for the images of 1D
// textures, 2 for those of 2D textures and of glDrawPixels, glReadPixels
// and glCopyPixels, 0 for the others (3D textures). The 2D filter comes
// before the separable one where both are on. -1: none.
inline int filter_for(const Modes &m, int dims)
{
	if (dims == 1)
		return m.on & (ON_FILTER << FILTER_1D) ? FILTER_1D : -1;
	if (dims != 2)
		return -1;
	return m.on & (ON_FILTER << FILTER_2D) ? FILTER_2D : m.on & (ON_FILTER << FILTER_SEPARABLE) ? FILTER_SEPARABLE : -1;
}

// The size a w by h image has after convolution, which is the size that a
// texture's level is given and that is tested for errors (3.6.5, Border
// Mode REDUCE): not below 0
inline void convolved_size(const Modes &m, const Objects &o, int dims, int &w, int &h)
{
	const int fi = filter_for(m, dims);
	if (fi < 0 || m.border_mode[fi] != REDUCE || o.filter[fi].w == 0 || o.filter[fi].h == 0)
		return;
	w = w - o.filter[fi].w + 1 > 0 ? w - o.filter[fi].w + 1 : 0;
	h = h - o.filter[fi].h + 1 > 0 ? h - o.filter[fi].h + 1 : 0;
}

// An image through the stages after glPixelTransfer's scale, bias and
// maps. 'matrix' is the colour matrix, or NULL for the identity. False if
// no image is left: convolution reduced it to nothing, or the histogram
// or the minimum and maximum is a sink (the pixels are counted, and go no
// further).
inline bool run(const Modes &m, Objects &o, const float *matrix, std::vector<float> &rgba, int &w, int &h, int dims,
	std::vector<float> &room)
{
	if (w <= 0 || h <= 0)
		return false;
	if (m.on & (ON_TABLE << TABLE_COLOR))
		lookup(o.table[TABLE_COLOR], &rgba[0], (size_t)w * h);
	const int fi = filter_for(m, dims);
	if (fi >= 0) {
		if (!convolve(o.filter[fi], fi == FILTER_SEPARABLE, m.border_mode[fi], m.border_color[fi], rgba, w, h, room))
			return false;
		scale_bias(m.post_convolution_scale, m.post_convolution_bias, &rgba[0], (size_t)w * h);
	}
	const size_t pixels = (size_t)w * h;
	if (m.on & (ON_TABLE << TABLE_POST_CONVOLUTION))
		lookup(o.table[TABLE_POST_CONVOLUTION], &rgba[0], pixels);
	if (matrix)
		color_matrix(matrix, &rgba[0], pixels);
	if (!m.post_matrix_plain())
		scale_bias(m.post_matrix_scale, m.post_matrix_bias, &rgba[0], pixels);
	if (m.on & (ON_TABLE << TABLE_POST_COLOR_MATRIX))
		lookup(o.table[TABLE_POST_COLOR_MATRIX], &rgba[0], pixels);
	if (m.on & ON_HISTOGRAM) {
		count(o.histogram, &rgba[0], pixels);
		if (o.histogram.sink)
			return false;
	}
	if (m.on & ON_MINMAX) {
		least_most(o.minmax, &rgba[0], pixels);
		if (o.minmax.sink)
			return false;
	}
	return true;
}


// --- What the queries return ---

// A value as an integer or float of a type, for a query of a table, a
// filter or the minimum and maximum: a colour component by table 4.7
// (unsigned types hold 0 to 1, signed ones -1 to 1, a float anything),
// to the type's whole width. With 'counts' (the histogram) the value is a
// count, which is not scaled: it is kept to what the type holds.
inline uint32_t query_bits(float c, uint32_t type, bool counts)
{
	if (type == gl_image::FLOAT) {
		uint32_t u;
		memcpy(&u, &c, 4);
		return u;
	}
	const bool is_signed = type == gl_image::BYTE || type == gl_image::SHORT || type == gl_image::INT;
	const int bits = gl_image::type_bytes(type) * 8;
	const double top = is_signed ? ldexp(1.0, bits - 1) - 1 : ldexp(1.0, bits) - 1;		// The type's greatest
	double v = c;
	if (counts) {
		v = v < 0 ? 0 : v > top ? top : v;
		return (uint32_t)(int64_t)v;
	}
	const double full = ldexp(1.0, bits) - 1;
	if (is_signed) {
		v = v < -1 ? -1 : v > 1 ? 1 : v;
		return (uint32_t)(int32_t)floor((full * v - 1) * 0.5 + 0.5);
	}
	v = v < 0 ? 0 : v > 1 ? 1 : v;
	return (uint32_t)(int64_t)(full * v + 0.5);
}

// One row of w colours (four floats a pixel) into a format and type, as a
// query packs them: as gl_image::pack_color_row() does for a picture, but
// to the type's own precision and without the clamp a float does not have
inline void pack_query_row(const float *rgba, int w, uint32_t format, uint32_t type, bool swap, bool counts, uint8_t *row)
{
	const gl_image::Packed p = gl_image::packed(type);
	const int n = gl_image::components(format), size = gl_image::type_bytes(type);
	for (int x = 0; x < w; x++, rgba += 4) {
		float v[4];
		gl_image::from_rgba(rgba, format, v);
		if (p.n) {
			uint32_t word = 0;
			for (int k = 0; k < p.n; k++) {
				const double max = (double)((1u << p.bits[k]) - 1);
				const double c = counts ? (double)v[k] : (double)gl_image::clamp01(v[k]) * max + 0.5;
				word |= (uint32_t)(c < 0 ? 0 : c > max ? max : c) << p.shift[k];
			}
			gl_image::put_bytes(row, p.bytes, swap, word);
			row += p.bytes;
			continue;
		}
		for (int k = 0; k < n; k++, row += size)
			gl_image::put_bytes(row, size, swap, query_bits(v[k], type, counts));
	}
}

}	// namespace gl_imaging

#endif
