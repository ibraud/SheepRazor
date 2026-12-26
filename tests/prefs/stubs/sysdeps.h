/*
 *  sysdeps.h - stand-in for the prefs unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Only what BasiliskII/src/prefs.cpp and SheepRazor/src/prefs_items.cpp
 *  need: the integer types and loff_t.
 */

#ifndef SYSDEPS_H
#define SYSDEPS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef uintptr_t uintptr;
typedef off_t loff_t;

#endif
