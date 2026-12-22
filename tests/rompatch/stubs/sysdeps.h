/*
 *  sysdeps.h - stand-in for the ROM patch test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Only what SheepRazor/src/rom_patches.cpp needs: the integer types and
 *  the byte-order calls. The other headers are the emulator's own, apart
 *  from cpu_emulation.h, which puts guest memory in the test's hands.
 */

#ifndef SYSDEPS_H
#define SYSDEPS_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef uintptr_t uintptr;
typedef intptr_t intptr;
typedef int64_t loff_t;

#define EMULATED_PPC 1
#define POWERPC_ROM 1

#define FOURCC(a,b,c,d) (((uint32)(a) << 24) | ((uint32)(b) << 16) | ((uint32)(c) << 8) | (uint32)(d))

#endif
