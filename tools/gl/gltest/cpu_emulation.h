// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Stands in for the emulator's cpu_emulation.h in gltest: the guest's
// memory is one host buffer, with its RAM at the start
#ifndef CPU_EMULATION_H
#define CPU_EMULATION_H
extern uint32 RAMBase, RAMSize;
extern uint8 *guest_memory;		// Guest address guest_base
extern uint32 guest_base;
static inline uint8 *Mac2HostAddr(uint32 a) { return guest_memory + (a - guest_base); }
static inline uint32 ReadMacInt8(uint32 a) { return Mac2HostAddr(a)[0]; }
static inline uint32 ReadMacInt16(uint32 a) { const uint8 *p = Mac2HostAddr(a); return (p[0] << 8) | p[1]; }
static inline uint32 ReadMacInt32(uint32 a) { const uint8 *p = Mac2HostAddr(a); return ((uint32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline void WriteMacInt8(uint32 a, uint32 v) { Mac2HostAddr(a)[0] = v; }
static inline void WriteMacInt16(uint32 a, uint32 v) { uint8 *p = Mac2HostAddr(a); p[0] = v >> 8; p[1] = v; }
static inline void WriteMacInt32(uint32 a, uint32 v) { uint8 *p = Mac2HostAddr(a); p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static inline void *Mac_memset(uint32 a, int c, size_t n) { return memset(Mac2HostAddr(a), c, n); }
static inline void *Host2Mac_memcpy(uint32 a, const void *src, size_t n) { return memcpy(Mac2HostAddr(a), src, n); }
#endif
