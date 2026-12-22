/*
 *  gl_guest.cpp - The guest's memory as the OpenGL state machine reads and writes it
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "gl_guest.h"
#include "gl_log.h"

namespace gl {

uint8 *blob_data = NULL;
uint32 blob_size = 0;

bool not_readable()
{
	Missing("pointers outside RAM");
	return false;
}

}
