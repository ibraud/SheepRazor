/*
 *  pk_active.h - processActiveTime counted on the host's clock (the
 *                NewWorld pseudo-kernel, Mac OS 9.1 to 9.2.2)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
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
 */

#ifndef PK_ACTIVE_H
#define PK_ACTIVE_H

#include <stdint.h>
#include <stddef.h>

/*
 *  The Process Manager counts a process's processActiveTime
 *  (GetProcessInformation) as the sum, over its turns, of Ticks at the
 *  switch out minus Ticks at the switch in. A process that sleeps in
 *  WaitNextEvent is woken just after a tick, so a turn shorter than a tick
 *  adds 0, every time. The 9.2.2 installer waits until each Installer
 *  Engine's processActiveTime is above 0, and on a fast host the Engine's
 *  turns are all that short: the installer stands still until host jitter
 *  pushes one across a tick (PLAN.md, "Open faults").
 *
 *  This counts the host time of every turn instead. The pseudo-kernel sees
 *  each switch of blue's process (MPSetBlueProcessID, whose ID is the low
 *  long of the process's serial number) and calls note_switch; the patch on
 *  GetProcessInformation (pm_active.cpp) gives answer() in place of the
 *  guest's value. tests/newworld/test_pk_active.cpp checks it on a clock of
 *  its own.
 */

#define PK_ACTIVE_TICK_US 16626		// the ROM's tick task's period (pk_tick.h), which moves Ticks
#define PK_ACTIVE_PIDS 64			// the processes kept; past that the one switched to least recently goes

// The test's mutants (PK_ACTIVE_MUTANT=N), each wrong in one way: 1 gives
// the guest's value (the fault as it is), 2 rounds down, 3 can give less
// than the guest's value
#ifndef PK_ACTIVE_MUTANT
#define PK_ACTIVE_MUTANT 0
#endif

class PkActiveTime {
	struct Entry {
		bool used;
		uint32_t pid;
		uint64_t total;				// host us of its finished turns
		uint64_t in_at;				// host us at the last switch to it
		uint32_t first_ticks;		// Ticks at its first turn
	};
	Entry e[PK_ACTIVE_PIDS];
	bool have_cur;
	uint32_t cur;

	Entry *find(uint32_t pid)
	{
		for (int i = 0; i < PK_ACTIVE_PIDS; i++)
			if (e[i].used && e[i].pid == pid)
				return &e[i];
		return NULL;
	}
	// A free entry, else the one switched to least recently
	Entry *slot(void)
	{
		Entry *old = NULL;
		for (int i = 0; i < PK_ACTIVE_PIDS; i++) {
			if (!e[i].used)
				return &e[i];
			if (!old || e[i].in_at < old->in_at)
				old = &e[i];
		}
		return old;
	}

public:
	PkActiveTime() { reset(); }

	// Nothing known: at power-on and when the guest restarts
	void reset(void)
	{
		for (int i = 0; i < PK_ACTIVE_PIDS; i++)
			e[i].used = false;
		have_cur = false;
		cur = 0;
	}

	// Blue now runs process `to`; ticks is Ticks then
	void note_switch(uint32_t to, uint64_t now_us, uint32_t ticks)
	{
		if (have_cur)
			if (Entry *c = find(cur))
				c->total += now_us - c->in_at;
		Entry *n = find(to);
		if (!n) {
			n = slot();
			n->used = true;
			n->pid = to;
			n->total = 0;
			n->first_ticks = ticks;
		}
		n->in_at = now_us;
		cur = to;
		have_cur = true;
	}

	// What processActiveTime should say for pid, given the guest's value and
	// processLaunchDate: the larger of the guest's value and the host time
	// of its turns in ticks, to the nearest; the current process's turn
	// counts up to now_us. A pid never switched to gets the guest's value. A
	// pid whose first turn came more than a tick before its launch date
	// belonged to an earlier process: its count starts again, and the
	// guest's value is given.
	uint32_t answer(uint32_t pid, uint32_t guest_active, uint32_t launch_ticks, uint64_t now_us)
	{
#if PK_ACTIVE_MUTANT == 1
		return guest_active;
#endif
		Entry *x = find(pid);
		if (!x)
			return guest_active;
		if (x->first_ticks + 1 < launch_ticks) {
			x->total = 0;
			x->first_ticks = launch_ticks;
			if (have_cur && cur == pid)
				x->in_at = now_us;
			return guest_active;
		}
		const uint64_t host = x->total + (have_cur && cur == pid ? now_us - x->in_at : 0);
#if PK_ACTIVE_MUTANT == 2
		const uint32_t t = (uint32_t)(host / PK_ACTIVE_TICK_US);
#else
		const uint32_t t = (uint32_t)((host + PK_ACTIVE_TICK_US / 2) / PK_ACTIVE_TICK_US);
#endif
#if PK_ACTIVE_MUTANT == 3
		return t;
#endif
		return t > guest_active ? t : guest_active;
	}
};

#endif
