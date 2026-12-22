/*
 *  cpu_emulation.h - stand-in for the gamepad driver's unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Guest memory is the test's own (test_driver.cpp).
 */

#ifndef CPU_EMULATION_H
#define CPU_EMULATION_H

extern uint32 ReadMacInt8(uint32 addr);
extern uint32 ReadMacInt16(uint32 addr);
extern uint32 ReadMacInt32(uint32 addr);
extern void WriteMacInt8(uint32 addr, uint32 v);
extern void WriteMacInt16(uint32 addr, uint32 v);
extern void WriteMacInt32(uint32 addr, uint32 v);
extern void *Mac_memset(uint32 addr, int c, size_t n);

#endif
