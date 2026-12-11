/*
 *  seamless_windows.cpp - Seamless mode: the Windows side of the host windows
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  What utils_macosx.mm does with Cocoa for seamless mode, done with Win32.
 *
 *  On macOS a window's shape only says where it takes clicks; what it shows
 *  follows the alpha of its pixels. On Windows the shape becomes the
 *  window's region (SetWindowRgn), which decides both: outside it the
 *  window is neither drawn nor hit. So the region alone decides here, and
 *  set_mouse_ignore() has nothing to do.
 */

#include "sysdeps.h"

#if defined(ENABLE_SEAMLESS) && defined(USE_SDL3)

#include <windows.h>
#include <SDL3/SDL.h>
#include "seamless.h"
#include <string.h>
#include <vector>

static HWND hwnd_of(SDL_Window *window)
{
	if (!window)
		return NULL;
	return (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}

static bool is_ours(HWND w)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(w, &pid);
	return pid == GetCurrentProcessId();
}

static bool on_screen(HWND w)
{
	return IsWindowVisible(w) && !IsIconic(w);
}

// Where each of the given windows is in the host's front-to-back order of
// this process's windows: rank[i] is the position of wins[i], or -1 if it
// is not on screen.
void seamless_window_ranks(SDL_Window **wins, int n, int *rank)
{
	std::vector<HWND> hw(n);
	for (int i = 0; i < n; i++) {
		hw[i] = hwnd_of(wins[i]);
		rank[i] = -1;
	}
	int pos = 0, found = 0;
	for (HWND w = GetTopWindow(NULL); w && found < n; w = GetWindow(w, GW_HWNDNEXT)) {
		if (!on_screen(w) || !is_ours(w))
			continue;
		for (int i = 0; i < n; i++)
			if (rank[i] < 0 && hw[i] == w) {
				rank[i] = pos;
				found++;
			}
		pos++;
	}
}

// Bits describing a window, as on macOS: 1 visible, 2 ignores mouse events
// (never here: the region decides), 4 the foreground window, 8 in a
// full-screen Space (none here)
int seamless_window_state(SDL_Window *window)
{
	HWND w = hwnd_of(window);
	if (!w)
		return 0;
	return (on_screen(w) ? 1 : 0) | (GetForegroundWindow() == w ? 4 : 0);
}

// Is the emulator the active host application?
bool seamless_app_active(void)
{
	if (seamless::debug_active)	// testctl "debug active on"
		return true;
	HWND f = GetForegroundWindow();
	return f && is_ours(f);
}

// Windows has no menu bar across the top of the screen. The guest screen
// is laid out in the work area, which leaves out the taskbar.
int seamless_host_menubar_height(void)
{
	return 0;
}

// A host window standing in for one guest window. SDL makes a borderless
// window a pop-up with no caption or sizing frame, so the host draws no
// shadow for it and offers no way to move it or snap it. A click in it
// still brings it to the front at once, where macOS waits for the guest
// (see PLAN.md, the Windows 11 host track).
void seamless_setup_window(SDL_Window *)
{
}

// The overlay carrying the guest menu bar and open menus: above every
// other window while the emulator is the active application, hidden
// otherwise (macOS hides it on deactivation by itself).
void seamless_setup_overlay(SDL_Window *window)
{
	HWND w = hwnd_of(window);
	if (!w)
		return;
	static bool hidden_here = false;
	if (!seamless_app_active()) {
		if (IsWindowVisible(w)) {
			ShowWindow(w, SW_HIDE);
			hidden_here = true;
		}
		return;
	}
	if (hidden_here) {
		hidden_here = false;
		ShowWindow(w, SW_SHOWNOACTIVATE);
	}
	if (!(GetWindowLongPtr(w, GWL_EXSTYLE) & WS_EX_TOPMOST))
		SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// The single overlay window of "screen seamless/overlay": always on top
void make_window_transparent(SDL_Window *window)
{
	HWND w = hwnd_of(window);
	if (w && !(GetWindowLongPtr(w, GWL_EXSTYLE) & WS_EX_TOPMOST))
		SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void set_mouse_ignore(SDL_Window *, int)
{
}

// Add rectangles to a region all at once
static void add_rects(HRGN rgn, std::vector<RECT> &rects)
{
	if (rects.empty())
		return;
	std::vector<char> buf(sizeof(RGNDATAHEADER) + rects.size() * sizeof(RECT));
	RGNDATA *d = (RGNDATA *)&buf[0];
	d->rdh.dwSize = sizeof(RGNDATAHEADER);
	d->rdh.iType = RDH_RECTANGLES;
	d->rdh.nCount = (DWORD)rects.size();
	d->rdh.nRgnSize = (DWORD)(rects.size() * sizeof(RECT));
	RECT b = rects[0];
	for (size_t i = 1; i < rects.size(); i++) {
		if (rects[i].left < b.left) b.left = rects[i].left;
		if (rects[i].top < b.top) b.top = rects[i].top;
		if (rects[i].right > b.right) b.right = rects[i].right;
		if (rects[i].bottom > b.bottom) b.bottom = rects[i].bottom;
	}
	d->rdh.rcBound = b;
	memcpy(d->Buffer, &rects[0], rects.size() * sizeof(RECT));
	HRGN part = ExtCreateRegion(NULL, (DWORD)buf.size(), d);
	if (part) {
		CombineRgn(rgn, rgn, part, RGN_OR);
		DeleteObject(part);
	}
	rects.clear();
}

// Make a window's region from its shape (pixels 0xffffffff or 0, one per
// unit of window size, as SDL has them). SDL sets a region too, but an
// all-clear shape gives none, which on Windows means the whole window; a
// window that has nothing to show yet then covered its whole frame.
void seamless_window_region(SDL_Window *window, SDL_Surface *shape)
{
	HWND w = hwnd_of(window);
	if (!w || !shape || !shape->pixels || SDL_BYTESPERPIXEL(shape->format) != 4)
		return;
	HRGN rgn = CreateRectRgn(0, 0, 0, 0);
	if (!rgn)
		return;
	std::vector<RECT> rects;
	for (int y = 0; y < shape->h; y++) {
		const Uint32 *p = (const Uint32 *)((const Uint8 *)shape->pixels + (size_t)y * shape->pitch);
		int x = 0;
		while (x < shape->w) {
			while (x < shape->w && !p[x])
				x++;
			const int x0 = x;
			while (x < shape->w && p[x])
				x++;
			if (x > x0) {
				RECT r = { x0, y, x, y + 1 };
				rects.push_back(r);
			}
		}
		if (rects.size() >= 4000)
			add_rects(rgn, rects);
	}
	add_rects(rgn, rects);
	if (!SetWindowRgn(w, rgn, TRUE))		// The system owns the region if this succeeds
		DeleteObject(rgn);
}

#endif // ENABLE_SEAMLESS && USE_SDL3
