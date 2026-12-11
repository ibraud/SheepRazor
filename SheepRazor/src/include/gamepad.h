/*
 *  gamepad.h - Host game controllers as InputSprocket devices in the guest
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

#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <string>

// InputSprocket looks in the Extensions folder for files of type 'shlb',
// creator 'insp', and loads the code fragments they hold as drivers. Ours
// (tools/gamepad/mkdriver.py makes it) holds only stubs: each loads the
// address found at XLM_GAMEPAD_ENTRY and jumps there with r12 set to its
// number below. The driver itself is gamepad/gamepad.cpp.
//
// tools/gamepad/mkprobe.py makes a small test application whose main
// routine enters the same way, with r12 = GAMEPAD_PROBE_MAIN.

// Numbers the stubs put in r12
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

// Layout of the driver's data section; tools/gamepad/mkdriver.py must agree
enum {
	GAMEPAD_DATA_INIT_TVECT = 0,		// TVECTs of the init and term routines
	GAMEPAD_DATA_TERM_TVECT = 8,
	GAMEPAD_DATA_IMPORTS = 16,			// Imported TVECT addresses, in the order below
	GAMEPAD_IMPORT_COUNT = 12,
	GAMEPAD_DATA_TVECTS = GAMEPAD_DATA_IMPORTS + 4 * GAMEPAD_IMPORT_COUNT,	// TVECTs of calls 2 and up
	GAMEPAD_DATA_SCRATCH = GAMEPAD_DATA_TVECTS + 8 * (GAMEPAD_CALL_COUNT - 2),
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

// Layout of the probe application's data section; tools/gamepad/mkprobe.py
// must agree. Its imports are listed in gamepad.cpp and in mkprobe.py.
enum {
	GAMEPAD_PROBE_MAIN_TVECT = 0,
	GAMEPAD_PROBE_IMPORTS = 8,			// 24 imported TVECT addresses
	GAMEPAD_PROBE_IMPORT_COUNT = 24,
	GAMEPAD_PROBE_QD = 128,				// QuickDraw's globals, 206 bytes
	GAMEPAD_PROBE_SCRATCH = 512,
	GAMEPAD_PROBE_SCRATCH_SIZE = 4096,
	GAMEPAD_PROBE_DATA_SIZE = GAMEPAD_PROBE_SCRATCH + GAMEPAD_PROBE_SCRATCH_SIZE
};

// Calls guest code with eight arguments (sheepshaver_glue.cpp)
extern uint32 call_macos8(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4,
	uint32 arg5, uint32 arg6, uint32 arg7, uint32 arg8);

// Open SDL's gamepad subsystem if the "gamepad" pref is on. Call once,
// after ThunksInit(), on the thread that handles SDL events.
extern void GamepadInit(void);
extern void GamepadExit(void);

// Address the driver jumps to (for XLM_GAMEPAD_ENTRY); 0 when "gamepad" is
// off, which makes the driver fail to load
extern uint32 GamepadEntry(void);

// A stub was called. 'call' is r12, toc the caller's r2 (the fragment's
// data section), args r3 to r10, sp r1. Returns the new r3.
extern uint32 GamepadDispatch(uint32 call, uint32 toc, const uint32 *args, uint32 sp);

// An SDL event, from the thread that handles them. Returns true if it was
// a gamepad event.
union SDL_Event;
extern bool GamepadEvent(const SDL_Event *event);

// testctl's "pad" command: a virtual controller for tests
extern std::string GamepadTestCommand(const char *args);

#endif
