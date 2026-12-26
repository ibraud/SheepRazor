/*
 *  sysdeps.h - What video_blit.cpp needs of an emulator's sysdeps.h, for
 *  test_thousands.cpp
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The blitters are built as the emulators build them on every host they
 *  run on today: with direct (or real) addressing and SDL video, which
 *  picks the blitter from the guest surface's masks.
 */

#ifndef TEST_BLIT_SYSDEPS_H
#define TEST_BLIT_SYSDEPS_H

#include <stdint.h>
#include <string.h>

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;

#define UVAL64(a) (a ## ULL)
#define DIRECT_ADDRESSING 1

#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define WORDS_BIGENDIAN 1
#endif

#endif
