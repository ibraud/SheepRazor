/*
 *  gl_log.h - What the OpenGL state machine tells its host
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GL_LOG_H
#define GL_LOG_H

namespace gl {

// Provided by whoever runs the state machine (opengl.cpp in the emulator,
// the tests for themselves): a line in the log under the call being made,
// and a note (once per text) that the guest asked for something we do
// not do
void Note(const char *fmt, ...);
void Missing(const char *what);

}

#endif
