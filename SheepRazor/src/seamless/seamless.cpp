/*
 *  seamless.cpp - Seamless window mode: guest window tracking and screen mask
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The guest's Window Manager keeps every window of every application in a
 *  tree of "layers". This file reads that tree straight out of guest memory
 *  and turns it into a per-pixel mask saying which parts of the guest screen
 *  belong to a window, the menu bar or an open menu. Everything else is the
 *  guest desktop, which seamless mode does not show.
 *
 *  Offsets were verified on Mac OS 9.0.4; see PLAN.md and tools/guestwin.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "seamless.h"
#include "seamless_guest.h"
#include "seamless_hooks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#if !defined(_WIN32)
#include <sys/time.h>
#endif
#include <algorithm>

namespace seamless {

/*
 *  The emulator's guest memory, for the readers in seamless_guest.cpp
 *
 *  Only low memory and RAM are mapped. A stray pointer read would crash the
 *  emulator, so every address taken from the guest is checked first.
 */

static inline bool mapped(uint32 addr, uint32 len)
{
	const uint64 end = (uint64)addr + len;
	if (end <= 0x3000)
		return true;
	return addr >= RAMBase && end <= (uint64)RAMBase + RAMSize;
}

class EmulatorMemory : public GuestMemory {
public:
	virtual bool Read(uint32 addr, uint8 *dst, uint32 len) const
	{
		if (!mapped(addr, len))
			return false;
		Mac2Host_memcpy(dst, addr, len);
		return true;
	}
};
static EmulatorMemory guest_memory;

bool ReadWindows(std::vector<Window> &out)
{
	return ReadWindowTree(guest_memory, out);
}

bool ReadGuestDisplays(std::vector<GuestDisplay> &out)
{
	return ReadDeviceList(guest_memory, out);
}

bool GuestButtonDown(void)
{
	return (ReadMacInt8(LM_MBState) & 0x80) == 0;
}


/*
 *  Mask
 */

static std::vector<uint8> base_mask;		// Windows, menu bar and menus
static std::vector<uint16> owner_map;		// Which window shows at each pixel
static bool per_window = false;
static volatile bool show_desktop = false;
static bool show_desktop_applied = false;
static uint32 generation = 0;
static std::vector<uint8> final_mask;		// base_mask plus drawing seen during a drag
static std::vector<uint8> prev_mask;
static std::vector<uint32> drag_ref;		// Frame at the moment the button went down
static std::vector<uint16> drag_owner;		// Which window owned each pixel at that moment
static int mask_w = 0, mask_h = 0;
static bool had_drag_ref = false;
static bool drag_mask_valid = false;		// final_mask holds a drag's mask, made from the current drag_ref

static std::vector<Display> displays;		// Main display first; empty: one display, the whole canvas
static int origin_x = 0, origin_y = 0;		// Guest global coordinates of the canvas's top left corner

// For DisplaysCopy(): a fixed array, which a reader on another thread can
// copy while it changes without reading freed memory, as it could a vector
static const int SHARED_MAX = 8;
static Display shared_displays[SHARED_MAX];
static volatile int shared_count = 0;

void SetDisplays(const std::vector<Display> &d, int ox, int oy)
{
	displays = d;
	origin_x = ox;
	origin_y = oy;
	const int n = (int)std::min(d.size(), (size_t)SHARED_MAX);
	for (int i = 0; i < n; i++)
		shared_displays[i] = d[i];
	shared_count = n;
}

int DisplaysCopy(Display *out, int max, int &ox, int &oy)
{
	const int n = std::min((int)shared_count, max);
	for (int i = 0; i < n; i++)
		out[i] = shared_displays[i];
	ox = origin_x;
	oy = origin_y;
	return n;
}
const std::vector<Display> &Displays(void) { return displays; }
int OriginX(void) { return origin_x; }
int OriginY(void) { return origin_y; }

static std::vector<Window> windows;			// Last good window list
static std::vector<MenuRect> menus;
static int mbar_height = 0;
static uint32 base_sig = 0;					// Signature of what base_mask was built from

static uint32 fnv(uint32 h, const void *data, size_t n)
{
	const uint8 *p = (const uint8 *)data;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static void fill_span(void *, int y, int x0, int x1)
{
	memset(&base_mask[(size_t)y * mask_w + x0], 0xff, x1 - x0);
}

static void fill_rect(int top, int left, int bottom, int right)
{
	if (top < 0) top = 0;
	if (left < 0) left = 0;
	if (bottom > mask_h) bottom = mask_h;
	if (right > mask_w) right = mask_w;
	for (int y = top; y < bottom; y++)
		if (left < right)
			memset(&base_mask[(size_t)y * mask_w + left], 0xff, right - left);
}

static void own_span(void *ctx, int y, int x0, int x1)
{
	const uint16 id = (uint16)(size_t)ctx;
	uint16 *p = &owner_map[(size_t)y * mask_w + x0];
	for (int n = x1 - x0; n > 0; n--)
		*p++ = id;
}

static void build_base(void)
{
	generation++;
	memset(&base_mask[0], 0, base_mask.size());
	memset(&owner_map[0], 0, owner_map.size() * sizeof(uint16));
	for (size_t i = windows.size(); i-- > 0; )		// Back to front, so the front window wins
		RasteriseRegion(&windows[i].region[0], windows[i].region.size(), mask_w, mask_h, own_span, (void *)(i + 1));
	if (!per_window)
		for (size_t i = 0; i < windows.size(); i++)
			RasteriseRegion(&windows[i].region[0], windows[i].region.size(), mask_w, mask_h, fill_span, NULL);
	if (show_desktop_applied)
		memset(&base_mask[0], 0xff, base_mask.size());
	if (displays.empty())
		fill_rect(0, 0, mbar_height, mask_w);
	else										// The menu bar is on the main display
		fill_rect(displays[0].y, displays[0].x, displays[0].y + mbar_height, displays[0].x + displays[0].w);
	for (size_t i = 0; i < menus.size(); i++)	// One pixel of frame, two of shadow
		fill_rect(menus[i].top - 1, menus[i].left - 1, menus[i].bottom + 2, menus[i].right + 2);
}

// SEAMLESS_DEBUG=dragcheck: after a drag's mask was brought up to date in
// one rectangle only, work it out over the whole frame too and count the
// pixels where the two differ. A pixel may differ for a call or two (the
// guest has drawn it and the frame compare has not reported it yet); one
// that goes on differing was missed. A line every 60 such calls on standard
// error, with the most pixels the drag added to the mask in that time.
static void drag_check(int width, int height, const uint8 *fb, int pitch, const uint16 *was)
{
	static std::vector<uint8> whole, scratch, age;
	static unsigned calls = 0, late_calls = 0, late_pixels = 0, missed = 0, most = 0;
	const size_t n = (size_t)width * height;
	if (age.size() != n)
		age.assign(n, 0);
	whole.resize(n);
	scratch.assign(n, 0);
	MaskRect(width, 0, 0, width, height, &base_mask[0], &whole[0], &scratch[0], fb, pitch, &drag_ref[0], &owner_map[0], was, per_window);
	unsigned late = 0, added = 0;
	for (int y = 0; y < height; y++) {
		const size_t at = (size_t)y * width;
		if (memcmp(&final_mask[at], &base_mask[at], width) != 0)
			for (int x = 0; x < width; x++)
				added += final_mask[at + x] != base_mask[at + x];
		if (memcmp(&whole[at], &final_mask[at], width) == 0) {
			memset(&age[at], 0, width);
			continue;
		}
		for (int x = 0; x < width; x++) {
			if (whole[at + x] == final_mask[at + x])
				age[at + x] = 0;
			else {
				late++;
				if (age[at + x] < 255 && ++age[at + x] == 8)
					missed++;
			}
		}
	}
	late_pixels += late;
	if (added > most)
		most = added;
	if (late)
		late_calls++;
	if (++calls % 60 == 0) {
		fprintf(stderr, "seamless dragcheck: %u calls, %u with late pixels (%u pixel-calls), %u pixels missed for 8 calls, most pixels shown for a drag %u\n",
			calls, late_calls, late_pixels, missed, most);
		most = 0;
	}
}

Rect Update(int width, int height, const uint8 *fb, int pitch, const Rect *changed)
{
	Rect dirty = {0, 0, 0, 0};
	if (width <= 0 || height <= 0)
		return dirty;

	bool rebuilt = false;
	if (width != mask_w || height != mask_h) {
		mask_w = width; mask_h = height;
		base_mask.assign((size_t)width * height, 0);
		owner_map.assign((size_t)width * height, 0);
		final_mask.assign((size_t)width * height, 0);
		prev_mask.assign((size_t)width * height, 0);
		drag_ref.clear();
		had_drag_ref = false;
		drag_mask_valid = false;
		base_sig = 0;
		rebuilt = true;
	}

	// Gather what the base mask depends on; keep the old list on a bad read
	std::vector<Window> now;
	if (ReadWindows(now)) {
		if (origin_x || origin_y)
			for (size_t i = 0; i < now.size(); i++) {	// To canvas coordinates
				Window &w = now[i];
				w.top -= origin_y; w.bottom -= origin_y; w.content_top -= origin_y;
				w.left -= origin_x; w.right -= origin_x;
				OffsetRegion(w.region, -origin_x, -origin_y);
			}
		windows.swap(now);
		HookTick(!windows.empty());
	}
	ReadMenuRects(guest_memory, menus);
	if (origin_x || origin_y)
		for (size_t i = 0; i < menus.size(); i++) {
			menus[i].top -= origin_y; menus[i].bottom -= origin_y;
			menus[i].left -= origin_x; menus[i].right -= origin_x;
		}
	// The guest sets the menu bar height to 0 while a contextual menu is
	// open (seen with the Finder's), while a program such as a full-screen
	// game hides the menu bar, and through a restart. The overlay shows the
	// guest's top rows all the same, as high as the menu bar last was: the
	// host's menu bar is under them, and with the rows above them black
	// (video_sdl3.cpp), its lower part showed through.
	static int shown_mbar_height = 20;
	mbar_height = MenuBarRows((int16)ReadMacInt16(LM_MBarHeight), shown_mbar_height);

	uint32 sig = 2166136261u;
	for (size_t i = 0; i < windows.size(); i++) {
		sig = fnv(sig, &windows[i].addr, sizeof(uint32));
		sig = fnv(sig, &windows[i].region[0], windows[i].region.size());
	}
	if (!menus.empty())
		sig = fnv(sig, &menus[0], menus.size() * sizeof(MenuRect));
	sig = fnv(sig, &mbar_height, sizeof(mbar_height));
	if (!displays.empty())
		sig = fnv(sig, &displays[0], displays.size() * sizeof(Display));
	const bool sd = show_desktop;
	if (sd != show_desktop_applied) {
		show_desktop_applied = sd;
		rebuilt = true;
	}
	if (sig != base_sig || rebuilt) {
		base_sig = sig;
		build_base();
		rebuilt = true;
	}

	// While the button is held, the guest may draw outside any window (drag
	// outlines, for instance). Show whatever differs from the frame captured
	// when the button went down.
	const bool button = GuestButtonDown();
	const bool can_ref = fb != NULL && pitch >= width * 4;
	bool new_ref = false;
	if (button && can_ref && !had_drag_ref) {
		new_ref = true;
		drag_ref.resize((size_t)width * height);
		for (int y = 0; y < height; y++)
			memcpy(&drag_ref[(size_t)y * width], fb + (size_t)y * pitch, (size_t)width * 4);
		drag_owner = owner_map;
		had_drag_ref = true;
	} else if (!button && had_drag_ref) {
		had_drag_ref = false;
		rebuilt = true;						// Drop whatever the drag added
	}

	if (!rebuilt && !had_drag_ref) {
		drag_mask_valid = false;
		return dirty;						// Nothing can have changed
	}

	// The part of the mask to work out again. All of it, unless the last
	// call left a drag's mask behind and nothing it was built from has
	// changed but the frame: then only where the caller says the frame may
	// have changed. A whole-frame compare at each call cost 14 to 40% of
	// the emulation thread while the button was held.
	const bool drag_now = had_drag_ref && menus.empty() && can_ref;
	int rx0 = 0, ry0 = 0, rx1 = width, ry1 = height;
	if (!rebuilt && !new_ref && drag_now && drag_mask_valid && changed != NULL) {
		rx0 = changed->x < 0 ? 0 : changed->x;
		ry0 = changed->y < 0 ? 0 : changed->y;
		rx1 = changed->x + changed->w > width ? width : changed->x + changed->w;
		ry1 = changed->y + changed->h > height ? height : changed->y + changed->h;
		if (changed->w <= 0 || changed->h <= 0 || rx1 <= rx0 || ry1 <= ry0)
			return dirty;					// The frame is as it was
	}
	const bool part = rx1 - rx0 < width || ry1 - ry0 < height;
	drag_mask_valid = drag_now;

	const uint16 *was = drag_owner.size() == owner_map.size() ? &drag_owner[0] : NULL;
	dirty = MaskRect(width, rx0, ry0, rx1, ry1, &base_mask[0], &final_mask[0], &prev_mask[0],
		drag_now ? fb : NULL, pitch, drag_now ? &drag_ref[0] : NULL, &owner_map[0], was, per_window);
	if (debug_drag_check && part)
		drag_check(width, height, fb, pitch, was);
	return dirty;
}

void SetPerWindow(bool on) { per_window = on; }
void SetShowDesktop(bool on) { show_desktop = on; }
bool ShowDesktop(void) { return show_desktop; }
const std::vector<Window> &Windows(void) { return windows; }
const uint16 *OwnerMap(void) { return owner_map.empty() ? NULL : &owner_map[0]; }
uint32 Generation(void) { return generation; }
bool MenuOpen(void) { return !menus.empty(); }

bool HitAt(int x, int y)
{
	if (x < 0 || y < 0 || x >= mask_w || y >= mask_h || owner_map.empty())
		return false;
	return owner_map[(size_t)y * mask_w + x] != 0 || OpaqueAt(x, y);
}

bool debug_no_raise = false;
bool debug_no_overlay = false;
bool debug_drag_check = false;
bool debug_active = false;
bool space_mode = false;
bool debug_space = false;
volatile bool program_mode = false;
bool host_pixels_only = false;

void DebugSwitchesFromEnv(void)
{
	static bool done = false;
	if (done)
		return;
	done = true;
	const char *e = getenv("SEAMLESS_DEBUG");
	if (!e || !*e)
		return;
	std::string s(e);
	size_t start = 0;
	while (start <= s.size()) {
		size_t end = s.find(',', start);
		if (end == std::string::npos)
			end = s.size();
		const std::string w = s.substr(start, end - start);
		if (w == "noraise") debug_no_raise = true;
		else if (w == "nooverlay") debug_no_overlay = true;
		else if (w == "space") debug_space = true;
		else if (w == "dragcheck") debug_drag_check = true;
		else if (!w.empty()) fprintf(stderr, "SEAMLESS_DEBUG: unknown switch '%s'\n", w.c_str());
		start = end + 1;
	}
	DebugLog("switches from SEAMLESS_DEBUG: noraise %d nooverlay %d space %d",
		(int)debug_no_raise, (int)debug_no_overlay, (int)debug_space);
}

void DebugLog(const char *fmt, ...)
{
	static FILE *f = NULL;
	static bool tried = false;
	if (!tried) {
		tried = true;
		const char *path = getenv("SEAMLESS_LOG");
		if (path && *path)
			f = fopen(path, "a");
	}
	if (!f)
		return;
#ifdef _WIN32
	SYSTEMTIME st;
	GetLocalTime(&st);
	fprintf(f, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
#else
	struct timeval tv;
	gettimeofday(&tv, NULL);
	struct tm tmv;
	time_t t = tv.tv_sec;
	localtime_r(&t, &tmv);
	fprintf(f, "%02d:%02d:%02d.%03d ", tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(tv.tv_usec / 1000));
#endif
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fflush(f);
}

static TickInfo tick_info = {0, 0, 0, 0, false};
void SetTickInfo(const TickInfo &info) { tick_info = info; }
TickInfo GetTickInfo(void) { return tick_info; }

const uint8 *Mask(void)
{
	return final_mask.empty() ? NULL : &final_mask[0];
}

bool OpaqueAt(int x, int y)
{
	if (x < 0 || y < 0 || x >= mask_w || y >= mask_h || prev_mask.empty())
		return false;
	return prev_mask[(size_t)y * mask_w + x] != 0;
}

}
