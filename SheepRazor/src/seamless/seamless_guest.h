/*
 *  seamless_guest.h - Seamless window mode: the guest's own records, read from its memory
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef SEAMLESS_GUEST_H
#define SEAMLESS_GUEST_H

#include "seamless.h"

namespace seamless {

// Guest memory as the readers below see it. The emulator's is in
// seamless.cpp; tests/seamless gives them one built by hand.
class GuestMemory {
public:
	virtual ~GuestMemory() {}
	// Copy 'len' bytes at 'addr' to 'dst'. Returns false, with nothing
	// copied, unless all of them are mapped: a stray pointer taken from the
	// guest must not be followed.
	virtual bool Read(uint32 addr, uint8 *dst, uint32 len) const = 0;
};

// Low memory globals and limits the readers and the hooks share
const uint32 LM_Ticks      = 0x016A;
const uint32 LM_MBState    = 0x0172;	// Bit 7 set = mouse button up
const uint32 LM_JGNEFilter = 0x029A;
const uint32 LM_MTemp      = 0x0828;	// Mouse location
const uint32 LM_MainDevice = 0x08A4;
const uint32 LM_DeviceList = 0x08A8;
const uint32 LM_CurApName  = 0x0910;	// Pascal string, 31 characters at most
const uint32 LM_LayerPtr   = 0x0A90;	// Always points at some layer
const uint32 LM_MBSaveLoc  = 0x0B5C;	// Handle to the open-menu save area
const uint32 LM_MBarHeight = 0x0BAA;
const uint32 LM_ToolTable  = 0x0E00;	// Toolbox trap table

// The Window Manager's tree of layers and windows. Fills 'out' front to
// back with the visible windows, in guest global coordinates. Returns
// false, leaving 'out' untouched, if the tree could not be read
// consistently (a pointer into nowhere, a list that does not end).
bool ReadWindowTree(const GuestMemory &mem, std::vector<Window> &out);

// The rectangles of the open menus, outermost first; none if no menu is open
struct MenuRect { int16 top, left, bottom, right; };
void ReadMenuRects(const GuestMemory &mem, std::vector<MenuRect> &out);

// The device list. False if it could not be read or is empty.
bool ReadDeviceList(const GuestMemory &mem, std::vector<GuestDisplay> &out);

// The front application's layer: that of the frontmost window other than
// the floating system windows, or 0
uint32 FrontLayer(const std::vector<Window> &ws);

}

#endif
