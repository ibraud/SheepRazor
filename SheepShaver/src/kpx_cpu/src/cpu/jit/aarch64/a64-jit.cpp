/*
 *  a64-jit.cpp - Builds the AArch64 JIT under a name of its own
 *
 *  The Xcode project already compiles the dyngen JIT's ppc-jit.cpp, and
 *  two sources with the same name would produce the same object file.
 *
 *  Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "ppc-jit.cpp"
