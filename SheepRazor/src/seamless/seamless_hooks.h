/*
 *  seamless_hooks.h - Seamless window mode: the routines put into the guest
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef SEAMLESS_HOOKS_H
#define SEAMLESS_HOOKS_H

#include "seamless.h"

#include <utility>

namespace seamless {

// Once a tick while the window tree is readable, from Update(): counts the
// hooks' ticks and puts them in when the guest is ready for them.
// windows_up: the tree holds a visible window.
void HookTick(bool windows_up);

// --- What the hooks decide without the guest (unit tested) ---

// When a routine of ours may go into the guest. Extensions that load
// during startup replace the same vectors, and installing among them was
// seen to crash the guest: so not until windows have been on screen for ten
// seconds (the Finder is up), or two minutes at most. Both are counted
// here, in ticks with the window tree readable: the guest's own tick count
// survives a restart for a while, and went by it, the hooks would go in at
// the very start of the next boot.
class InstallWait {
public:
	enum { WINDOWS_TICKS = 600, READABLE_TICKS = 7200 };
	InstallWait() : windows(0), readable(0) {}
	void Reset(void) { windows = 0; readable = 0; }
	// One more tick. Returns whether the wait is over.
	bool Tick(bool windows_up)
	{
		readable++;
		windows = windows_up ? windows + 1 : 0;
		return windows >= WINDOWS_TICKS || readable >= READABLE_TICKS;
	}
	int Windows(void) const { return windows; }		// Ticks windows have been on screen
	int Readable(void) const { return readable; }	// Ticks the tree has been readable
private:
	int windows, readable;
};

// The process serial numbers of the applications seen so far, by layer.
// An application's is asked for once, from its own event loop, and not
// until its layer has been seen for two seconds, to stay clear of one that
// is still starting up.
class LayerProcesses {
public:
	enum { SETTLE_TICKS = 120, MAX_LAYERS = 64 };
	// 'layer' is fetching an event at tick 'now': is its process to be asked
	// for now? Notes the layer as seen.
	bool Wanted(uint32 layer, int now);
	void Learn(uint32 layer, uint32 psn_hi, uint32 psn_lo);
	bool Find(uint32 layer, uint32 &psn_hi, uint32 &psn_lo) const;
	void Clear(void) { known.clear(); seen.clear(); }
private:
	struct Process { uint32 layer, psn_hi, psn_lo; };
	std::vector<Process> known;
	std::vector<std::pair<uint32, int> > seen;		// Layer, tick first seen
};

// How long the front application may sleep in WaitNextEvent, in ticks, so
// that a pointer it draws itself follows the host's: 'since_move' ticks
// after the pointer last moved
inline uint32 SleepLimit(int since_move) { return since_move < 15 ? 1 : 3; }

}

#endif
