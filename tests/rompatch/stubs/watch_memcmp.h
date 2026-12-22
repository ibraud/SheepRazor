/*
 *  watch_memcmp.h - lets the ROM patch test see rom_patches.cpp's searches
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Included in front of rom_patches.cpp (-include). The file searches the
 *  ROM with memcmp, one offset after the other; here memcmp becomes a call
 *  that the test watches, so that it can tell which pattern a failed
 *  PatchROM() last looked for, and where. Every header the file uses is
 *  read first, so that only its own code is changed.
 */

#include "sysdeps.h"
#include "rom_patches.h"
#include "main.h"
#include "prefs.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "sony.h"
#include "disk.h"
#include "cdrom.h"
#include "audio.h"
#include "audio_defs.h"
#include "serial.h"
#include "macos_util.h"
#include "thunks.h"
#include "pseudo_kernel.h"
#include "debug.h"

extern int test_watch_memcmp(const void *a, const void *b, size_t n);
#define memcmp test_watch_memcmp
