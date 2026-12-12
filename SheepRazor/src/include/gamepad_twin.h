/*
 *  gamepad_twin.h - One host controller that SDL lists twice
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

#ifndef GAMEPAD_TWIN_H
#define GAMEPAD_TWIN_H

#include <stdint.h>
#include <string>

// On macOS, SDL can see one controller through two back ends: its own HID
// driver (HIDAPI) and Apple's GameController framework (MFi). It drops the
// MFi entry when HIDAPI has a device of the same vendor and product. An MFi
// controller that SDL cannot identify gets Apple's vendor id instead, and
// then both entries stay: a Switch Online N64 controller came up as
// "Nintendo N64 Controller" (HIDAPI) and "N64 Controller" (MFi). Such an
// MFi entry is taken as the twin of a HIDAPI entry whose name contains its
// name. No other pair is matched. Kept apart from gamepad.cpp, which needs
// SDL, for tests/gamepad.

struct GamepadIdentity {
	char backend;			// Byte 14 of SDL's GUID: 'h' HIDAPI, 'm' MFi, 'v' virtual, 0 others
	uint16_t vendor, product;
	std::string name;
};

const uint16_t GAMEPAD_VENDOR_APPLE = 0x05ac;

inline bool gamepad_is_mfi_twin(const GamepadIdentity &mfi, const GamepadIdentity &hidapi)
{
	return mfi.backend == 'm' && mfi.vendor == GAMEPAD_VENDOR_APPLE && !mfi.name.empty() &&
		hidapi.backend == 'h' && hidapi.name.find(mfi.name) != std::string::npos;
}

inline const char *gamepad_backend_name(char backend)
{
	switch (backend) {
	case 'h': return "HIDAPI";
	case 'm': return "MFi";
	case 'v': return "virtual";
	case 0: return "other";
	default: return "?";
	}
}

#endif
