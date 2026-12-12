/*
 *  cpu_emulation.h - stand-in for the Time Manager unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Guest memory and Execute68k are the test's own (test_timer.cpp).
 */

#ifndef CPU_EMULATION_H
#define CPU_EMULATION_H

extern uint32 ReadMacInt16(uint32 addr);
extern uint32 ReadMacInt32(uint32 addr);
extern void WriteMacInt16(uint32 addr, uint32 v);
extern void WriteMacInt32(uint32 addr, uint32 v);

struct M68kRegisters;
extern void Execute68k(uint32 addr, M68kRegisters *r);

#endif
