// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Stands in for the emulator's sysdeps.h when the OpenGL code is built into gltest
#ifndef SYSDEPS_H
#define SYSDEPS_H
// The emulator's builds define USE_SDL3 when they use SDL3; this one always
// does, and gpu_sdl.cpp leaves the GPU out without it
#ifndef USE_SDL3
#define USE_SDL3 1
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
// On Windows the emulator's sysdeps.h brings in the Win32 declarations, which
// thread_name.h (through row_bands.h) uses. Their near and far are empty
// macros there, and names of variables in gltest.cpp.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef near
#undef far
#endif
typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;
#endif
