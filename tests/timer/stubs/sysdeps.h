/*
 *  sysdeps.h - stand-in for the Time Manager unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Only what BasiliskII/src/timer.cpp needs. PRECISE_TIMING stays off, so
 *  the per-platform timer thread and its locking are not built; the task
 *  list and TimerInterrupt's walk are the same code in every configuration.
 *  Times are microseconds, on a clock the test sets.
 */

#ifndef SYSDEPS_H
#define SYSDEPS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef uintptr_t uintptr;

typedef int64 tm_time_t;

#endif
