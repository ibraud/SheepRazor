/*
 *  gamepad_guest.h - What the gamepad driver and its probe share on the
 *  guest side: strings in guest memory, and the probe's entry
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

#ifndef GAMEPAD_GUEST_H
#define GAMEPAD_GUEST_H

#include <string>

#include "sysdeps.h"

// Calls guest code with eight arguments (sheepshaver_glue.cpp); the others
// are declared in sysdeps.h
extern uint32 call_macos8(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4,
	uint32 arg5, uint32 arg6, uint32 arg7, uint32 arg8);

namespace gamepad {

// A Pascal string in guest memory, with ? for what is not ASCII
std::string pstring(uint32 addr);
void write_pstring(uint32 addr, const std::string &s, int max);

// The program running now
std::string program_name(void);

// The probe application's main routine (gamepad_probe.cpp); toc is its
// data section. Returns the new r3.
uint32 probe_main(uint32 toc);

}	// namespace gamepad

#endif
