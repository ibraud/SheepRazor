/*
 *  macos_util.h - stand-in for the gamepad driver's unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  The check the driver makes before it asks InputSprocket for memory.
 */

#ifndef MACOS_UTIL_H
#define MACOS_UTIL_H

extern void GuestHeapCall(const char *what, uint32 detail);

#endif
