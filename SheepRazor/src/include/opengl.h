/*
 *  opengl.h - OpenGL for the guest, provided by the emulator
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef OPENGL_H
#define OPENGL_H

// The guest's applications link against a library named OpenGLLibrary.
// Ours (tools/gl/mkgllib.py makes it) has the same exports as Apple's, but
// each is a stub that jumps to the address found at XLM_OPENGL_ENTRY with
// the number of the call in r12. The emulator does the call and returns
// to the application. Calls made through the record that the library's
// glc_cc points to, as Apple's GLU makes them, have 0x1000 added to the
// number and an extra first argument.

// A call as the guest made it
struct GLCall {
	uint32 gpr[8];		// r3 to r10: the first eight words of arguments
	double fpr[13];		// f1 to f13: floating-point arguments, in order
	uint32 sp;			// r1: words past the eighth are at sp + 24 + 4 * n
	uint32 toc;			// r2: the library's data section, one per application
};

// Make the entry point. Call once, after ThunksInit().
extern void GLInit(void);

// Address the library jumps to (for XLM_OPENGL_ENTRY), or 0 when the
// guest is not to have OpenGL
extern uint32 GLEntry(void);

// The guest called function number 'index' of the library. Returns the
// new r3.
extern uint32 GLDispatch(uint32 index, const GLCall &call);

// The library's initialisation and termination routines come as these
// with a number for the list of calls the library was made from. A
// library whose number is not GLLayout(), the number of the emulator's
// own list, fails to load, and standard error says why.
const uint32 GL_INIT_CALL = 0x80000000, GL_TERM_CALL = 0xc0000000, GL_LAYOUT_MASK = 0x3fffffff;
extern uint32 GLLayout(void);

// The primary display's gamma ramp (mac_gamma) changed. OpenGL's output is
// drawn through how far it is from the ramp the Mac had while no program
// had the library loaded.
extern void GLGammaChanged(void);

// 256 red, 256 green and 256 blue values: the Mac's own ramp, and what
// OpenGL's pixels go through (NULL when they go as they are)
extern const uint8 *GLGammaBase(void);
extern const uint8 *GLGammaRamp(void);

// The guest's VBL interrupt, called by video drivers that support swaps
// returning before the picture is read back: a picture still on its way
// goes into its window here if the program made no call since. Without
// these calls every swap waits for its picture.
extern void GLVBL(void);

// How many pictures OpenGL has written into the guest's pixels so far, at a
// swap or later. Any thread may read it: a video driver that skips its
// compare of an unchanged frame can look here for writes it did not see.
extern uint32 GLPicturesWritten(void);

#endif
