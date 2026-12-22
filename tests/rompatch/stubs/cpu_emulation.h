/*
 *  cpu_emulation.h - stand-in for the ROM patch test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Guest memory is the test's: the ROM area is a buffer, everything else a
 *  small block that swallows writes (test_guest_byte in test_patches.cpp).
 */

#ifndef CPU_EMULATION_H
#define CPU_EMULATION_H

const uint32  ROM_SIZE = 0x400000;				// Size of ROM file
const uint32  ROM_AREA_SIZE = 0x500000;			// Size of ROM area
const uintptr DR_EMULATOR_BASE = 0x68070000;	// Address of DR emulator code
const uint32  DR_EMULATOR_SIZE = 0x10000;		// Size of DR emulator code
const uintptr DR_CACHE_BASE = 0x69000000;		// Address of DR cache
const uint32  DR_CACHE_SIZE = 0x80000;			// Size of DR Cache
const uintptr KERNEL_DATA_BASE = 0x68ffe000;	// Address of Kernel Data

extern uint32 RAMBase;
extern uint32 RAMSize;
extern uint8 *RAMBaseHost;
extern uint32 ROMBase;
extern uint8 *ROMBaseHost;

extern uint8 *test_guest_byte(uint32 addr);

static inline uint32 ReadMacInt8(uint32 addr) { return *test_guest_byte(addr); }
static inline void WriteMacInt8(uint32 addr, uint32 v) { *test_guest_byte(addr) = (uint8)v; }
static inline uint32 ReadMacInt16(uint32 addr) { return (ReadMacInt8(addr) << 8) | ReadMacInt8(addr + 1); }
static inline void WriteMacInt16(uint32 addr, uint32 v) { WriteMacInt8(addr, v >> 8); WriteMacInt8(addr + 1, v); }
static inline uint32 ReadMacInt32(uint32 addr) { return (ReadMacInt16(addr) << 16) | ReadMacInt16(addr + 2); }
static inline void WriteMacInt32(uint32 addr, uint32 v) { WriteMacInt16(addr, v >> 16); WriteMacInt16(addr + 2, v); }
static inline uint8 *Mac2HostAddr(uint32 addr) { return test_guest_byte(addr); }
static inline void *Mac_memset(uint32 addr, int c, size_t n) { for (size_t i = 0; i < n; i++) WriteMacInt8(addr + i, c); return NULL; }
static inline void *Host2Mac_memcpy(uint32 dest, const void *src, size_t n) { for (size_t i = 0; i < n; i++) WriteMacInt8(dest + i, ((const uint8 *)src)[i]); return NULL; }

struct M68kRegisters;
extern void Execute68k(uint32, M68kRegisters *r);
extern void Execute68kTrap(uint16 trap, M68kRegisters *r);
extern uint32 call_macos(uint32 tvect);
extern uint32 call_macos1(uint32 tvect, uint32 arg1);
extern uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2);
extern uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3);
extern uint32 call_macos4(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4);
extern uint32 call_macos5(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5);
extern uint32 call_macos6(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6);
extern uint32 call_macos7(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6, uint32 arg7);

#endif
