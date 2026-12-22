/*
 *  rave_soft.h - The RAVE engine's own rasteriser
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef RAVE_SOFT_H
#define RAVE_SOFT_H

#include "rave_renderer.h"

namespace rave {

// A renderer that draws on the CPU, straight into 'pixels'. Arguments as
// NewRenderer()'s.
Renderer *NewSoftRenderer(int w, int h, uint32 *pixels, const uint8 *clip);

}

#endif
