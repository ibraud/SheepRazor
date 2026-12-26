/*
 *  host_cpu_check.h - The processor features an x86 build needs
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  The OpenGL, RAVE and GPU code of an x86 build is compiled for SSE3
 *  (GRAPHICS_CXXFLAGS in the Unix and Windows configure.ac; the macOS
 *  build's default x86_64 target goes further, to SSE4.1, which every
 *  x86_64 Mac has). On a processor without SSE3 the emulator would stop
 *  on an illegal instruction in the middle of a guest's drawing, so it
 *  asks first, before the static constructors and main() (check_host_cpu
 *  in main_unix.cpp and main_windows.cpp), and stops with a message.
 *  Intel's processors have SSE3 from the Pentium 4 of 2004 and the Core of
 *  2006 on, AMD's from the Athlon 64 of 2005 on; the Pentium M does not
 *  have it.
 */

#ifndef HOST_CPU_CHECK_H
#define HOST_CPU_CHECK_H

#include <stddef.h>
#include <stdint.h>
#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
#endif

// The message for a processor that lacks what the build needs, from what
// CPUID leaf 1 gave (have_leaf1 false: the processor has no such leaf), or
// NULL when it has it all
static inline const char *host_cpu_missing(bool have_leaf1, uint32_t ecx, uint32_t edx)
{
	const uint32_t ECX_SSE3 = 1u << 0, EDX_SSE2 = 1u << 26;
	if (have_leaf1 && (ecx & ECX_SSE3) && (edx & EDX_SSE2))
		return NULL;
	return "This build of SheepRazor needs a processor with SSE3, "
		"which this one does not have. Intel's processors have it from "
		"the Pentium 4 of 2004 and the Core of 2006 on, AMD's from the "
		"Athlon 64 of 2005 on.";
}

// The message for this host's processor, or NULL when it has what the
// build needs (always NULL on hosts other than x86)
static inline const char *host_cpu_check(void)
{
#if defined(__i386__) || defined(__x86_64__)
	unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
	bool have_leaf1 = __get_cpuid(1, &eax, &ebx, &ecx, &edx) != 0;
	return host_cpu_missing(have_leaf1, ecx, edx);
#else
	return NULL;
#endif
}

#endif
