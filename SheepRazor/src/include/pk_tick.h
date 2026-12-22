/*
 *  pk_tick.h - when the ROM's 60 Hz Time Manager task holds the host tick's
 *              60 Hz handler back (the NewWorld pseudo-kernel)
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

#ifndef PK_TICK_H
#define PK_TICK_H

#include <stdint.h>

// The task primes itself for 16626 us, and each of its runs runs the 60 Hz
// handler. The host tick (16625 us) skips the handler while the task is
// due, so that the task counts the tick. The hold ends PK_TICK_GRACE_US
// after the task is due: a task that is later than that is taken to have
// stopped, and the host tick runs the handler again. The grace covers the
// latency of the timer thread; a task later than it is counted twice (the
// host tick, then the task).
#define PK_TICK_GRACE_US 8000

// PrimeTime's time, in the Time Manager's units: positive is milliseconds,
// negative is minus microseconds. The tick task primes with -16626.
static inline uint64_t pk_tick_delay_us(int32_t mactime)
{
	if (mactime > 0)
		return (uint64_t)mactime * 1000;
	if (mactime < 0)
		return (uint64_t)(-(int64_t)mactime);
	return 0;
}

// The hold, for the state at `now`: `due` is when the task is next due (0:
// it has never primed itself)
static inline bool pk_tick_holds(uint64_t now, uint64_t due, uint64_t grace)
{
	return due != 0 && now < due + grace;
}

// The task is late: it is more than `grace` past when it was due. Its
// Time Manager entry then catches up on its missed schedule, one run after
// another, unless the entry is rescheduled from now (tmWakeUp cleared).
static inline bool pk_tick_late(uint64_t now, uint64_t due, uint64_t grace)
{
	return due != 0 && now > due + grace;
}

#endif
