// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Stands in for the emulator's sysdeps.h when the RAVE engine is built into
// tests/rave. USE_SDL3 stays undefined, so gpu_sdl.cpp has no GPU and the
// engine draws with its own rasteriser.
#ifndef SYSDEPS_H
#define SYSDEPS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
// ntohl without Winsock: every Windows host has the low byte first
static inline uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }
#else
#include <arpa/inet.h>
#endif
typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;
// Calls into the guest come back to the test
extern uint32 call_macos1(uint32 tvect, uint32 arg1);
extern uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2);
extern uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3);
#endif
