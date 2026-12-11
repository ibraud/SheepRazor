/*
 *  icon_depth.h - The depth Icon Services draws an icon at, on screens of different depths
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Icon Services (seen in Mac OS 9.0.4) has a quick way of drawing an icon:
 *  it takes the icon's colour data for one depth, that of the current
 *  graphics device's pixel map, and copies it to the port. It does not look
 *  at the other devices. On a window that is drawn on directly, the current
 *  device is the main display, whichever display the window is on. The
 *  Finder's own redraw makes the window's display the current device and
 *  draws into an offscreen world of its depth.
 *
 *  So with the main display at millions of colours and another at 256, an
 *  icon on the other display was drawn from its 256-colour data by the
 *  Finder's redraw, but from its millions-of-colours data, matched to the
 *  nearest of the display's 256 colours, when it was selected or deselected:
 *  pixels of the icon were left a shade off. The other way round, its
 *  256-colour data was drawn on the millions display.
 *
 *  icon_draw_depth() gives the depth the quick way should use: for a colour
 *  port drawn straight on the screen, that of the screen device holding most
 *  of the icon's rectangle; otherwise the current device's, as before.
 *  Memory is read through M, which has
 *      bool ok(uint32 addr, uint32 len)   readable guest memory
 *      uint16 r16(uint32 addr), uint32 r32(uint32 addr)
 *  so that the rule can be tested without a guest.
 */

#ifndef ICON_DEPTH_H
#define ICON_DEPTH_H

#include <stdint.h>

namespace icon_depth {

enum {
	kDeviceList = 0x8a8,										// Low memory
	kGdFlags = 20, kGdPMap = 22, kGdNextGD = 30, kGdRect = 34,	// GDevice
	kPmBaseAddr = 0, kPmBounds = 6, kPmPixelSize = 32,			// PixMap
	kPortPixMap = 2, kPortVersion = 6,							// CGrafPort
	kScreenActive = 0x8000, kScreenDevice = 0x2000
};

template <class M> static bool handle_ptr(const M &m, uint32_t h, uint32_t len, uint32_t &p)
{
	if (h == 0 || !m.ok(h, 4))
		return false;
	p = m.r32(h);
	return p != 0 && m.ok(p, len);
}

// depth: the current device's pixel size, as read by Icon Services.
// cur_gdh: the current device (GetGWorld). port: the current port.
// rect: the icon's rectangle, local to the port (top, left, bottom, right).
template <class M> int16_t icon_draw_depth(const M &m, int16_t depth, uint32_t cur_gdh, uint32_t port, uint32_t rect)
{
	uint32_t gd, pm, ppm;
	if (!handle_ptr(m, cur_gdh, 42, gd) || !(m.r16(gd + kGdFlags) & kScreenDevice))
		return depth;		// Not a screen device: an offscreen world has the right depth
	if (!handle_ptr(m, m.r32(gd + kGdPMap), 34, pm))
		return depth;
	if (port == 0 || !m.ok(port, 8) || (m.r16(port + kPortVersion) & 0xc000) != 0xc000)
		return depth;		// Not a colour port
	if (!handle_ptr(m, m.r32(port + kPortPixMap), 34, ppm) || m.r32(ppm + kPmBaseAddr) != m.r32(pm + kPmBaseAddr))
		return depth;		// Not drawn straight on the screen
	if (rect == 0 || !m.ok(rect, 8))
		return depth;
	const int32_t dy = (int16_t)m.r16(ppm + kPmBounds), dx = (int16_t)m.r16(ppm + kPmBounds + 2);
	const int32_t top = (int16_t)m.r16(rect) - dy, left = (int16_t)m.r16(rect + 2) - dx;
	const int32_t bottom = (int16_t)m.r16(rect + 4) - dy, right = (int16_t)m.r16(rect + 6) - dx;
	int64_t best = 0;
	int16_t best_depth = depth;
	uint32_t h = m.ok(kDeviceList, 4) ? m.r32(kDeviceList) : 0;
	for (int n = 0; h != 0 && n < 16; n++) {
		uint32_t d, dpm;
		if (!handle_ptr(m, h, 42, d))
			break;
		if ((m.r16(d + kGdFlags) & (kScreenActive | kScreenDevice)) == (kScreenActive | kScreenDevice)
		 && handle_ptr(m, m.r32(d + kGdPMap), 34, dpm)) {
			const int32_t t = (int16_t)m.r16(d + kGdRect), l = (int16_t)m.r16(d + kGdRect + 2);
			const int32_t b = (int16_t)m.r16(d + kGdRect + 4), r = (int16_t)m.r16(d + kGdRect + 6);
			const int32_t w = (right < r ? right : r) - (left > l ? left : l);
			const int32_t ht = (bottom < b ? bottom : b) - (top > t ? top : t);
			if (w > 0 && ht > 0 && (int64_t)w * ht > best) {
				best = (int64_t)w * ht;
				best_depth = (int16_t)m.r16(dpm + kPmPixelSize);
			}
		}
		h = m.r32(d + kGdNextGD);
	}
	return best_depth;
}

} // namespace icon_depth

#endif
