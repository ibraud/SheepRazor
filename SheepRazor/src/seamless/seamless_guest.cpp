/*
 *  seamless_guest.cpp - Seamless window mode: the guest's own records, read from its memory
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
 *  tree of "layers". This file reads that tree, the open menus and the
 *  device list through a GuestMemory, and nothing else of the emulator:
 *  tests/seamless builds it by itself.
 *
 *  Offsets were verified on Mac OS 9.0.4; see PLAN.md and tools/guestwin.
 */

#include "seamless_guest.h"

namespace seamless {

/*
 *  Guest memory access, bounds checked
 *
 *  Only low memory and RAM are mapped. A stray pointer read would crash the
 *  emulator, so every address taken from the guest is checked first; 'ok'
 *  goes false at the first read that is not mapped, and stays so.
 */

struct Reader {
	const GuestMemory &mem;
	bool ok;
	explicit Reader(const GuestMemory &m) : mem(m), ok(true) {}
	bool bytes(uint32 a, uint8 *dst, uint32 len) { if (!mem.Read(a, dst, len)) { ok = false; return false; } return true; }
	uint8 u8(uint32 a)   { uint8 b[1]; return bytes(a, b, 1) ? b[0] : 0; }
	uint16 u16(uint32 a) { uint8 b[2]; return bytes(a, b, 2) ? (uint16)((b[0] << 8) | b[1]) : 0; }
	uint32 u32(uint32 a) { uint8 b[4]; return bytes(a, b, 4) ? ((uint32)b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3] : 0; }
	int16 s16(uint32 a)  { return (int16)u16(a); }
	uint32 ptr(uint32 a) { return u32(a) & 0x7fffffff; }	// Pointers may carry a flag in the top bit
	// What a handle at 'a' points to, or 0
	uint32 deref(uint32 a) { const uint32 h = ptr(a); return h ? ptr(h) : 0; }
};

static inline int16 be16(const uint8 *p) { return (int16)((p[0] << 8) | p[1]); }

// Window and layer records
const uint32 WR_LayerMark  = 0x4A;		// int16 0xDEAD in a layer
const uint32 WR_Visible    = 0x6E;
const uint32 WR_Hilited    = 0x6F;
const uint32 WR_StrucRgn   = 0x72;
const uint32 WR_ContRgn    = 0x76;
const uint32 WR_Parent     = 0x82;		// Layers only
const uint32 WR_Title      = 0x86;		// Windows only
const uint32 WR_Next       = 0x90;
const uint32 WR_FirstChild = 0x94;		// Layers only

const int MAX_NODES = 512;
const int MAX_DEPTH = 8;
const uint32 MAX_REGION = 16384;

static bool is_layer(Reader &r, uint32 rec)
{
	return r.u16(rec + WR_LayerMark) == 0xDEAD;
}

// The region a handle leads to. False if it is not a region that can be read.
static bool read_region(const GuestMemory &mem, uint32 handle, std::vector<uint8> &out)
{
	out.clear();
	if (!handle)
		return true;
	Reader r(mem);
	const uint32 p = r.ptr(handle);
	if (!r.ok || !p)
		return r.ok;
	const uint32 size = r.u16(p);
	if (!r.ok || size < 10 || size > MAX_REGION)
		return false;
	out.resize(size);
	if (!r.bytes(p, &out[0], size))
		out.clear();
	return r.ok;
}

// Top of a window's content region, where that lies within the window;
// else the window's own top. Bounds only, so just those are read.
static int16 read_content_top(const GuestMemory &mem, uint32 rec, const Window &w)
{
	Reader r(mem);
	const uint32 p = r.deref(rec + WR_ContRgn);
	if (!p)
		return w.top;
	const int16 top = r.s16(p + 2);
	return r.ok && top >= w.top && top <= w.bottom ? top : w.top;
}

// A window's title (a Pascal string behind a handle), MacRoman bytes
static std::string read_title(Reader &r, uint32 rec)
{
	const uint32 p = r.deref(rec + WR_Title);
	if (!p)
		return std::string();
	uint8 text[256];
	const uint8 n = r.u8(p);
	if (!r.mem.Read(p, text, 1 + (uint32)n))	// (Not r.bytes: a title cut off by the end of memory is left out, no more)
		return std::string();
	return std::string((const char *)text + 1, n);
}

// The window record at 'rec', which is visible. False (with the tree still
// good) if it shows nothing: its region cannot be read, or is empty. Such a
// window is left out; it must not stop the other windows from being tracked.
static bool read_window(Reader &r, uint32 rec, uint32 app_layer, bool floats, Window &w)
{
	w.addr = rec;
	w.app_layer = app_layer;
	w.hilited = r.u8(rec + WR_Hilited) != 0;
	w.floating = floats;
	if (!read_region(r.mem, r.ptr(rec + WR_StrucRgn), w.region))
		w.region.clear();
	if (!r.ok || w.region.size() < 10)
		return false;
	w.top = be16(&w.region[2]); w.left = be16(&w.region[4]);
	w.bottom = be16(&w.region[6]); w.right = be16(&w.region[8]);
	if (w.bottom <= w.top || w.right <= w.left)
		return false;
	w.content_top = read_content_top(r.mem, rec, w);
	w.title = read_title(r, rec);
	return true;
}

// The records from 'rec' along its siblings, and under each layer its own.
// Depth 0 is the root, depth 1 groups layers, depth 2 is an application.
static bool walk(Reader &r, uint32 rec, uint32 app_layer, int depth, int &budget, std::vector<Window> &out, bool floating = false)
{
	bool first = true;
	while (rec) {
		// The first layer under the root holds the floating system windows
		const bool floats = floating || (depth == 1 && first);
		first = false;
		if (--budget < 0 || depth > MAX_DEPTH)
			return false;
		const bool layer = is_layer(r, rec);
		const bool visible = r.u8(rec + WR_Visible) != 0;
		if (!r.ok)
			return false;
		if (layer) {
			if (visible && !walk(r, r.ptr(rec + WR_FirstChild), depth >= 1 ? rec : 0, depth + 1, budget, out, floats))
				return false;
		} else if (visible) {
			Window w;
			const bool shows = read_window(r, rec, app_layer, floats, w);
			if (!r.ok)
				return false;
			if (shows)
				out.push_back(w);
		}
		rec = r.ptr(rec + WR_Next);
		if (!r.ok)
			return false;
	}
	return true;
}

// The root of the tree, from the layer the low memory global names; 0 if
// that is no layer or the way up cannot be read
static uint32 root_layer(Reader &r)
{
	uint32 rec = r.ptr(LM_LayerPtr);
	if (!r.ok || !rec || !is_layer(r, rec) || !r.ok)
		return 0;
	for (int i = 0; ; i++) {
		const uint32 parent = r.ptr(rec + WR_Parent);
		if (!r.ok || i > MAX_DEPTH)
			return 0;
		if (!parent)
			return rec;
		if (!is_layer(r, parent) || !r.ok)
			return 0;
		rec = parent;
	}
}

bool ReadWindowTree(const GuestMemory &mem, std::vector<Window> &out)
{
	Reader r(mem);
	const uint32 root = root_layer(r);
	if (!root)
		return false;
	std::vector<Window> wins;
	int budget = MAX_NODES;
	if (!walk(r, root, 0, 0, budget, wins))
		return false;
	out.swap(wins);
	return true;
}

uint32 FrontLayer(const std::vector<Window> &ws)
{
	for (size_t i = 0; i < ws.size(); i++)
		if (!ws[i].floating)
			return ws[i].app_layer;
	return 0;
}


/*
 *  Open menus
 *
 *  The menu save area starts with the offset of the innermost open menu's
 *  entry, or 0 if no menu is open. Entries are 28 bytes, the first one at
 *  offset 28, and each begins with the menu's rectangle.
 */

void ReadMenuRects(const GuestMemory &mem, std::vector<MenuRect> &out)
{
	out.clear();
	Reader r(mem);
	const uint32 p = r.deref(LM_MBSaveLoc);
	if (!r.ok || !p)
		return;
	const uint32 last = r.u16(p);
	if (!r.ok || last < 28 || last > 28 * 16 || last % 28)
		return;
	for (uint32 off = 28; off <= last; off += 28) {
		MenuRect m;
		m.top = r.s16(p + off);
		m.left = r.s16(p + off + 2);
		m.bottom = r.s16(p + off + 4);
		m.right = r.s16(p + off + 6);
		if (!r.ok)
			break;
		if (m.bottom > m.top && m.right > m.left)
			out.push_back(m);
	}
}


/*
 *  The device list (GDevice records, each behind a handle)
 */

bool ReadDeviceList(const GuestMemory &mem, std::vector<GuestDisplay> &out)
{
	out.clear();
	Reader r(mem);
	const uint32 main_gd = r.ptr(LM_MainDevice);
	uint32 gd = r.ptr(LM_DeviceList);
	for (int n = 0; gd && n < 16 && r.ok; n++) {
		const uint32 p = r.ptr(gd);
		if (!r.ok || !p)
			return false;
		GuestDisplay d;
		d.refnum = r.s16(p);
		const uint16 flags = r.u16(p + 20);
		d.active = (flags & 0x8000) != 0;
		d.main = gd == main_gd;
		d.top = r.s16(p + 34); d.left = r.s16(p + 36);
		d.bottom = r.s16(p + 38); d.right = r.s16(p + 40);
		d.base = 0; d.row_bytes = 0; d.depth = 0;
		const uint32 pm = r.deref(p + 22);			// Its pixel map
		if (pm) {
			d.base = Reader(mem).u32(pm);			// The frame buffer itself is not in RAM
			d.row_bytes = r.u16(pm + 4) & 0x3fff;
			d.depth = r.u16(pm + 32);
		}
		if (!r.ok)
			return false;
		out.push_back(d);
		gd = r.ptr(p + 30);							// gdNextGD
	}
	return r.ok && !out.empty();
}

}
