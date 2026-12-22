/*
 *  sysdeps.h - stand-in for the Time Manager unit test
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Only what BasiliskII/src/timer.cpp needs. For test_timer.cpp
 *  PRECISE_TIMING stays off, so the per-platform timer thread and its
 *  locking are not built; the task list and TimerInterrupt's walk are the
 *  same code in every configuration. Times are microseconds, on a clock the
 *  test sets. With TIMER_HOST (test_host.cpp) the time type and the timer
 *  thread are the host's.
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

#ifdef TIMER_HOST

// test_host.cpp: the host's own time functions (timer_unix.cpp or
// timer_windows.cpp) and its own timer thread, as the emulator's sysdeps.h
// picks them.
#if defined(_WIN32)
#include <windows.h>
#include <time.h>
typedef int64 tm_time_t;
#define PRECISE_TIMING 1
#define PRECISE_TIMING_WINDOWS 1
extern void timer_init(void);
extern uint64 GetTicks_usec(void);
extern void Delay_usec(uint32 usec);
#else
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/time.h>
#include <sys/select.h>
#define HAVE_PTHREADS 1
#define HAVE_PTHREAD_COND_INIT 1
#define HAVE_PTHREAD_CANCEL 1
#if defined(__MACH__)
#include <mach/mach.h>
#include <mach/clock.h>
typedef mach_timespec_t tm_time_t;
#define PRECISE_TIMING 1
#define PRECISE_TIMING_MACH 1
#else
#define HAVE_CLOCK_GETTIME 1
#define HAVE_CLOCK_NANOSLEEP 1
typedef struct timespec tm_time_t;
#define PRECISE_TIMING 1
#define PRECISE_TIMING_POSIX 1
#endif
extern uint64 GetTicks_usec(void);
extern void Delay_usec(uint64 usec);
#endif

#else

typedef int64 tm_time_t;

#endif

#endif
