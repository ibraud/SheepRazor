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
#include "sysdeps.h"
#include "gamepad_stub.h"

// InputSprocket looks in the Extensions folder for files of type 'shlb',
// creator 'insp', and loads the code fragments they hold as drivers. Ours
// (tools/gamepad/mkdriver.py makes it) holds only stubs: each loads the
// address found at XLM_GAMEPAD_ENTRY and jumps there with r12 set to its
// number below. The driver itself is gamepad/gamepad.cpp.
//
// The same script makes a small test application whose main routine
// enters the same way, with r12 = GAMEPAD_PROBE_MAIN.
//
// The numbers the stubs and the emulator share are in gamepad_stub.h.

// Open SDL's gamepad subsystem if the "gamepad" pref is on. Call once,
// after ThunksInit(), on the thread that handles SDL events.
extern void GamepadInit(void);
extern void GamepadExit(void);

// Address the driver jumps to (for XLM_GAMEPAD_ENTRY); 0 when "gamepad" is
// off, which makes the driver fail to load
extern uint32 GamepadEntry(void);

// A stub was called. r12 holds its layout and number, toc is the caller's
// r2 (the fragment's data section), args r3 to r10, sp r1. Returns the new
// r3.
extern uint32 GamepadDispatch(uint32 r12, uint32 toc, const uint32 *args, uint32 sp);

// An SDL event, from the thread that handles them. Returns true if it was
// a gamepad event.
union SDL_Event;
extern bool GamepadEvent(const SDL_Event *event);

// testctl's "pad" command: a virtual controller for tests
extern std::string GamepadTestCommand(const char *args);

#endif
