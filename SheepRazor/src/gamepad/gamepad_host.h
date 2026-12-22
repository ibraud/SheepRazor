/*
 *  gamepad_host.h - What the gamepad driver's guest side asks of the host
 *  side: the controllers in their slots, the test controller, the log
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
 *
 *  gamepad_host.cpp implements this on SDL 3. The guest side (gamepad.cpp,
 *  gamepad_probe.cpp) sees controllers only through it, in the model's
 *  terms (gamepad_model.h): it includes no SDL header.
 *
 *  Two threads meet behind it. SDL's event thread keeps a snapshot of every
 *  controller under a lock; the emulation thread reads it through the
 *  calls below, and is the only one to call guest code.
 */

#ifndef GAMEPAD_HOST_H
#define GAMEPAD_HOST_H

#include <string>

#include "gamepad_model.h"

namespace gamepad {

// A line for GAMEPAD_LOG=FILE, stamped with the time
void glog(const char *fmt, ...);

// False in a build without SDL 3: no controllers, and the driver is not offered
bool host_supported(void);

// Whether controllers are on: the "gamepad" pref, and SDL's subsystem started
bool host_enabled(void);

// A slot's controller now. Slots are 0 to MAX_PADS - 1.
PadState host_read_pad(int slot);

// What makes a slot's controller a device: its name, its controls and
// their names, and the numbers that tell it from the slot's last one
struct PadInfo {
	std::string name;
	std::string control_names[S_COUNT];
	uint32_t has;					// Bit per Source: the controls it has
	uint32_t permanent_id;
	uint32_t serial;
};

// False when the slot has no controller
bool host_pad_info(int slot, PadInfo &out);

// The test controller (testctl "pad", and the probe): one virtual
// controller, with the standard buttons and Misc 1 and Misc 2
extern const char VIRTUAL_NAME[];
bool virtual_attach(std::string &err);
void virtual_detach(void);
bool virtual_axis(int axis, int value);
bool virtual_button(int button, bool down);		// button: a host button of the model

// Whether the event thread has put the test controller into a slot yet;
// others: the controllers in the other slots
bool virtual_seen(int &others);

}	// namespace gamepad

#endif
