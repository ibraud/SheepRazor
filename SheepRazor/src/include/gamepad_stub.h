/*
 *  gamepad_stub.h - What the gamepad driver's guest stubs and the emulator share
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

#ifndef GAMEPAD_STUB_H
#define GAMEPAD_STUB_H

// Numbers only, and no types: tools/gamepad/mkdriver.py reads the enums in
// this file, so that the stubs it makes and the emulator share them.

// A stub and the emulator must come from the same layout: one from another
// build has its imports and data elsewhere, and the emulator would call the
// wrong routines. So each stub puts its layout above its number in r12,
// (layout << GAMEPAD_STUB_LAYOUT_SHIFT) | number, and its data section
// holds the magic and the layout (at GAMEPAD_DATA_STUB_HEADER or
// GAMEPAD_PROBE_STUB_HEADER). The emulator refuses a stub whose layout is
// not its own. Builds before the layout was kept answer any number of
// GAMEPAD_CALL_COUNT or more but GAMEPAD_PROBE_MAIN with paramErr, so they
// refuse newer stubs too. Change GAMEPAD_STUB_LAYOUT with any change to the
// stubs, to the data layouts or to the import lists.
enum {
	GAMEPAD_STUB_MAGIC = 0x53526770,	// 'SRgp'
	GAMEPAD_STUB_LAYOUT = 1,			// Stubs from before carry 0
	GAMEPAD_STUB_LAYOUT_SHIFT = 8
};

// Numbers the stubs put in r12, below their layout
enum {
	GAMEPAD_INIT,						// The fragment's initialisation routine
	GAMEPAD_TERM,						// Its termination routine
	GAMEPAD_CHECK_CONFIGURATION,		// The four driver entry points ISp looks up by name
	GAMEPAD_FIND_AND_LOAD_DEVICES,
	GAMEPAD_DISPOSE_DEVICES,
	GAMEPAD_TICKLE,
	GAMEPAD_METAHANDLER,				// What ISpDevice_New is given
	GAMEPAD_SELECTOR_1,					// Device routines for selectors 1 to 18,
	GAMEPAD_CALL_COUNT = GAMEPAD_SELECTOR_1 + 18,	// as the metahandler hands them out
	GAMEPAD_PROBE_MAIN = 100			// The test application
};

// Layout of the driver's data section
enum {
	GAMEPAD_DATA_INIT_TVECT = 0,		// TVECTs of the init and term routines
	GAMEPAD_DATA_TERM_TVECT = 8,
	GAMEPAD_DATA_IMPORTS = 16,			// Imported TVECT addresses, in the order below
	GAMEPAD_IMPORT_COUNT = 12,
	GAMEPAD_DATA_TVECTS = GAMEPAD_DATA_IMPORTS + 4 * GAMEPAD_IMPORT_COUNT,	// TVECTs of calls 2 and up
	GAMEPAD_DATA_STUB_HEADER = GAMEPAD_DATA_TVECTS + 8 * (GAMEPAD_CALL_COUNT - 2),	// Magic, layout
	GAMEPAD_DATA_SCRATCH = GAMEPAD_DATA_STUB_HEADER + 8,
	GAMEPAD_SCRATCH_SIZE = 1024,		// Zero at load; room for the emulator's arguments
	GAMEPAD_DATA_SIZE = GAMEPAD_DATA_SCRATCH + GAMEPAD_SCRATCH_SIZE
};

// The driver's imports from InputSprocketLib, in data-section order
enum {
	ISP_DEVICE_NEW,
	ISP_DEVICE_DISPOSE,
	ISP_ELEMENT_NEW,
	ISP_ELEMENT_DISPOSE,
	ISP_ELEMENT_PUSH_SIMPLE_DATA,
	ISP_ELEMENT_PUSH_COMPLEX_DATA,
	ISP_UPTIME,
	ISP_GET_VERSION,
	ISP_DEVICE_GET_DEFINITION,
	ISP_ELEMENT_GET_INFO,
	ISP_DEVICE_IS_ACTIVE,
	ISP_DEVICE_GET_ELEMENT_LIST
};

// Layout of the probe application's data section. Its imports are listed
// in gamepad.cpp (the P_ list) and in mkdriver.py, which checks the two.
enum {
	GAMEPAD_PROBE_MAIN_TVECT = 0,
	GAMEPAD_PROBE_IMPORTS = 8,			// 44 imported TVECT addresses
	GAMEPAD_PROBE_IMPORT_COUNT = 44,
	GAMEPAD_PROBE_STUB_HEADER = GAMEPAD_PROBE_IMPORTS + 4 * GAMEPAD_PROBE_IMPORT_COUNT,	// Magic, layout
	GAMEPAD_PROBE_QD = 256,				// QuickDraw's globals, 206 bytes
	GAMEPAD_PROBE_SCRATCH = 512,
	GAMEPAD_PROBE_SCRATCH_SIZE = 4096,
	GAMEPAD_PROBE_DATA_SIZE = GAMEPAD_PROBE_SCRATCH + GAMEPAD_PROBE_SCRATCH_SIZE
};

#endif
