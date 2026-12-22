/*
 *  thunks.h - stand-in for the gamepad driver's unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  The entry the stubs jump to: a place in guest memory and an opcode.
 */

#ifndef THUNKS_H
#define THUNKS_H

enum { NATIVE_GAMEPAD = 1 };

extern uint32 NativeOpcode(int selector);

class SheepMem {
public:
	static uint32 ReserveProc(uint32 size);
};

#endif
