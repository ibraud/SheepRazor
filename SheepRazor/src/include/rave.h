/*
 *  rave.h - A RAVE (QuickDraw 3D Accelerator) drawing engine provided by
 *           the emulator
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

#ifndef RAVE_H
#define RAVE_H

// The guest finds drawing engines as plug-in files in its Extensions
// folder. Ours (tools/rave/mkplugin.py makes it) holds no engine: when the
// guest loads it, it jumps to the address found at XLM_RAVE_ENTRY, and
// from there on every method of the engine is a native routine here.

// Layout of the plug-in's data section, which the plug-in and the emulator
// agree on. There is one copy of it per guest application.
enum {
	RAVE_PLUGIN_REGISTER_ENGINE = 0,		// Imported: TVECT of QARegisterEngine
	RAVE_PLUGIN_REGISTER_DRAW_METHOD = 4,	// Imported: TVECT of QARegisterDrawMethod
	RAVE_PLUGIN_INIT_TVECT = 8,				// The plug-in's own initialisation routine
	RAVE_PLUGIN_METHODS = 16,				// Room for RAVE_PLUGIN_METHOD_COUNT TVECTs, filled in by the emulator
	RAVE_PLUGIN_METHOD_COUNT = 64,
	RAVE_PLUGIN_DATA_SIZE = RAVE_PLUGIN_METHODS + 8 * RAVE_PLUGIN_METHOD_COUNT
};

// Make the entry points. Call once, after ThunksInit().
extern void RaveInit(void);

// Address the plug-in jumps to (for XLM_RAVE_ENTRY)
extern uint32 RaveEntry(void);

// A method of the engine was called by the guest. 'method' is the number
// the entry stub was made with, toc the caller's r2 (the plug-in's data
// section), args r3 to r10 and f1 the first floating-point argument and
// result. Returns the new r3.
extern uint32 RaveDispatch(uint32 method, uint32 toc, const uint32 *args, double *f1);

#endif
