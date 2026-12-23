/*
 *  gl_pixel_names.h - OpenGL's numbers for the pixel path
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_PIXEL_NAMES_H
#define GL_PIXEL_NAMES_H

namespace gl {

// The names that only the pixel path's files use, apart from gl_enums.h's
namespace px {
enum {
	CURRENT_RASTER_COLOR = 0x0B04, CURRENT_RASTER_INDEX, CURRENT_RASTER_TEXTURE_COORDS, CURRENT_RASTER_POSITION,
	CURRENT_RASTER_POSITION_VALID, CURRENT_RASTER_DISTANCE,
	LINE_STIPPLE = 0x0B24, LINE_STIPPLE_PATTERN, LINE_STIPPLE_REPEAT,
	POLYGON_STIPPLE = 0x0B42,
	ACCUM_CLEAR_VALUE = 0x0B80,
	PIXEL_MAP_I_TO_I = 0x0C70, PIXEL_MAP_A_TO_A = 0x0C79,
	PIXEL_MAP_I_TO_I_SIZE = 0x0CB0, PIXEL_MAP_A_TO_A_SIZE = 0x0CB9,
	MAP_COLOR = 0x0D10, MAP_STENCIL, INDEX_SHIFT, INDEX_OFFSET, RED_SCALE, RED_BIAS, ZOOM_X, ZOOM_Y,
	GREEN_SCALE, GREEN_BIAS, BLUE_SCALE, BLUE_BIAS, ALPHA_SCALE, ALPHA_BIAS, DEPTH_SCALE, DEPTH_BIAS,
	COLOR = 0x1800, DEPTH, STENCIL,
	BITMAP = 0x1A00,
	ACCUM = 0x0100, LOAD, RETURN, MULT, ADD,
	AUX0 = 0x0409, AUX3 = 0x040C,
	ABGR_EXT = 0x8000,
	TEXTURE_RED_SIZE = 0x805C, TEXTURE_GREEN_SIZE, TEXTURE_BLUE_SIZE, TEXTURE_ALPHA_SIZE, TEXTURE_LUMINANCE_SIZE,
	TEXTURE_INTENSITY_SIZE
};
}

}

#endif
