/*
 *  testctl.h - Scripted test control channel
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef TESTCTL_H
#define TESTCTL_H

#include <string>

// Start the control channel if the "testctl" pref names a TCP port.
// Off by default. Listens on 127.0.0.1 only.
extern void TestCtlInit(void);
extern void TestCtlExit(void);

// Did a test script move or press the pointer in the last three seconds?
// The host pointer is not fed to the guest meanwhile.
extern bool TestCtlHoldsPointer(void);

// Carry out one command line and return its reply, "ok ..." or "err ..."
// (the channel's thread; testctl_commands.cpp)
extern std::string TestCtlCommand(const std::string &line);

#endif
