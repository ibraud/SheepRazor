/*
 *  sysdeps.h - stand-in for test_pm_active.cpp
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  The ROM patch test's stand-in, and the host clock, which the test sets.
 */

#ifndef PM_TEST_SYSDEPS_H
#define PM_TEST_SYSDEPS_H

#include "../../rompatch/stubs/sysdeps.h"

extern uint64 GetTicks_usec(void);

#endif
