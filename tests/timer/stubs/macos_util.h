/*
 *  macos_util.h - stand-in for the Time Manager unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 */

#ifndef MACOS_UTIL_H
#define MACOS_UTIL_H

enum {	// QElem struct
	qLink = 0,
	qType = 4
};

#ifdef TIMER_HOST
extern uint32 TimeToMacTime(time_t t);
#endif

#endif
