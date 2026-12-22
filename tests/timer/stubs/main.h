/*
 *  main.h - stand-in for the Time Manager unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 */

#ifndef MAIN_H
#define MAIN_H

// 68k register structure (for Execute68k())
struct M68kRegisters {
	uint32 d[8];
	uint32 a[8];
};

enum {
	INTFLAG_TIMER = 32
};

extern void SetInterruptFlag(uint32);
extern void TriggerInterrupt(void);
extern void ErrorAlert(const char *text);
extern void QuitEmulator(void);

#endif
