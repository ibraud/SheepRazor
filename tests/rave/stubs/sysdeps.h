// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Stands in for the emulator's sysdeps.h when the RAVE engine is built into
// tests/rave. USE_SDL3 stays undefined, so rave_gpu.cpp has no GPU and the
// engine draws with its own rasteriser.
#ifndef SYSDEPS_H
#define SYSDEPS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;
#endif
