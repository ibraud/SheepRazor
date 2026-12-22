/*
 *  thread_name.h - Name the calling thread, for sample, top -H and debuggers
 *
 *  Part of SheepRazor.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifndef THREAD_NAME_H
#define THREAD_NAME_H

// On Windows the Win32 declarations come from sysdeps.h, included first
#if !defined(_WIN32)
#include <pthread.h>
#endif

// Linux keeps 15 characters. A host without the call keeps the thread unnamed.
static inline void name_this_thread(const char *name)
{
#if defined(__APPLE__)
	pthread_setname_np(name);
#elif defined(__linux__)
	pthread_setname_np(pthread_self(), name);
#elif defined(_WIN32)
	typedef HRESULT (WINAPI *set_fn)(HANDLE, PCWSTR);
	HMODULE k = GetModuleHandleA("kernel32.dll");
	set_fn set = k ? (set_fn)(void *)GetProcAddress(k, "SetThreadDescription") : NULL;
	if (set) {
		WCHAR w[32];
		int i = 0;
		for (; name[i] && i < 31; i++)
			w[i] = (WCHAR)(unsigned char)name[i];
		w[i] = 0;
		set(GetCurrentThread(), w);
	}
#else
	(void)name;
#endif
}

#endif
