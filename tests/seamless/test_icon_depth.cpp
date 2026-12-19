/*
 *  test_icon_depth.cpp - Check the depth chosen for icons drawn on screens of different depths
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Builds guest memory with two screen devices (the main one at 0,0 and
 *  another to its right, as in a two-display seamless set-up) and checks
 *  icon_draw_depth() for a window on either display, an offscreen world,
 *  an icon across the two displays and memory that does not hold up.
 *  Run through tests/seamless/run.sh.
 */

#include "../../SheepRazor/src/include/icon_depth.h"

#include <stdio.h>
#include <string.h>
#include <vector>

struct Mem {
	std::vector<uint8_t> b;
	Mem() : b(0x10000, 0) {}
	bool ok(uint32_t a, uint32_t n) const { return a + n >= a && a + n <= b.size(); }
	uint16_t r16(uint32_t a) const { return ok(a, 2) ? (uint16_t)(b[a] << 8 | b[a + 1]) : 0; }
	uint32_t r32(uint32_t a) const { return ok(a, 4) ? (uint32_t)r16(a) << 16 | r16(a + 2) : 0; }
	void w16(uint32_t a, uint16_t v) { b[a] = v >> 8; b[a + 1] = (uint8_t)v; }
	void w32(uint32_t a, uint32_t v) { w16(a, v >> 16); w16(a + 2, (uint16_t)v); }
	void rect(uint32_t a, int t, int l, int bo, int r) { w16(a, t); w16(a + 2, l); w16(a + 4, bo); w16(a + 6, r); }
};

// A device at D (handle at D, record at D+8, pixel map handle at D+0x40,
// pixel map at D+0x48) with its base address, rectangle and depth
static void device(Mem &m, uint32_t d, uint32_t next, uint16_t flags, uint32_t base, int t, int l, int b, int r, int depth)
{
	m.w32(d, d + 8);
	m.w16(d + 8 + 20, flags);
	m.w32(d + 8 + 22, d + 0x40);
	m.w32(d + 8 + 30, next);
	m.rect(d + 8 + 34, t, l, b, r);
	m.w32(d + 0x40, d + 0x48);
	m.w32(d + 0x48, base);
	m.rect(d + 0x48 + 6, t, l, b, r);
	m.w16(d + 0x48 + 32, depth);
}

// A colour port at P whose pixel map (handle at P+0x20, map at P+0x28)
// has BASE, and puts local 0,0 at global (GY, GX)
static void port(Mem &m, uint32_t p, uint32_t base, int gy, int gx, uint16_t version = 0xc000)
{
	m.w32(p + 2, p + 0x20);
	m.w16(p + 6, version);
	m.w32(p + 0x20, p + 0x28);
	m.w32(p + 0x28, base);
	m.rect(p + 0x28 + 6, -gy, -gx, -gy + 2000, -gx + 6000);
}

static int failures = 0;
static void expect(const char *what, int got, int want)
{
	printf("%-58s %2d %s\n", what, got, got == want ? "ok" : "FAILED");
	if (got != want) {
		printf("    wanted %d\n", want);
		failures++;
	}
}

int main()
{
	enum { MAIN = 0x1000, OTHER = 0x1100, GWD = 0x1200, WIN = 0x2000, GW = 0x2100, RECT = 0x3000 };
	enum { SCREEN = 0xa000, MAINFLAGS = 0xbc21, OTHERFLAGS = 0xb421 };
	Mem m;
	m.w32(0x8a4, MAIN);
	m.w32(0x8a8, MAIN);
	device(m, MAIN, OTHER, MAINFLAGS, 0x50590000, 0, 0, 1430, 3440, 32);
	device(m, OTHER, 0, OTHERFLAGS, 0x55590000, 215, 3440, 1164, 4952, 8);
	// The window on the other display, its local 0,0 at global 300,3500
	port(m, WIN, 0x50590000, 300, 3500);
	m.rect(RECT, 60, 100, 92, 132);
	using icon_depth::icon_draw_depth;
	expect("window on the other display (millions main, 256 other)", icon_draw_depth(m, 32, MAIN, WIN, RECT), 8);

	device(m, MAIN, OTHER, MAINFLAGS, 0x50590000, 0, 0, 1430, 3440, 8);
	device(m, OTHER, 0, OTHERFLAGS, 0x55590000, 215, 3440, 1164, 4952, 32);
	expect("window on the other display (256 main, millions other)", icon_draw_depth(m, 8, MAIN, WIN, RECT), 32);

	port(m, WIN, 0x50590000, 300, 100);
	expect("window on the main display", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);

	// An icon across the edge: 32 wide, 12 on the main display, 20 on the other
	port(m, WIN, 0x50590000, 300, 3440 - 112);
	expect("icon mostly on the other display", icon_draw_depth(m, 8, MAIN, WIN, RECT), 32);
	port(m, WIN, 0x50590000, 300, 3440 - 120);
	expect("icon mostly on the main display", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);

	// An icon on no display keeps the current depth
	port(m, WIN, 0x50590000, 3000, 100);
	expect("icon off every display", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);

	// An offscreen world: its device is not a screen device
	device(m, GWD, 0, 0x0001, 0x18000000, 0, 0, 100, 100, 16);
	port(m, GW, 0x18000000, 0, 0);
	expect("offscreen world keeps its device's depth", icon_draw_depth(m, 16, GWD, GW, RECT), 16);
	// A port of its own pixels with the screen device current
	expect("port not drawn on the screen", icon_draw_depth(m, 8, MAIN, GW, RECT), 8);
	// The Finder's redraw: the window's display current, an offscreen world as the port
	expect("offscreen world with the other display current", icon_draw_depth(m, 8, OTHER, GW, RECT), 8);

	// An old (black and white) port
	port(m, WIN, 0x50590000, 300, 3500, 0);
	expect("old-style port", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);

	// An inactive display does not count
	port(m, WIN, 0x50590000, 300, 3500);
	device(m, OTHER, 0, OTHERFLAGS & ~0x8000, 0x55590000, 215, 3440, 1164, 4952, 32);
	expect("inactive display", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);
	device(m, OTHER, 0, OTHERFLAGS, 0x55590000, 215, 3440, 1164, 4952, 32);

	// Memory that does not hold up: the depth is left as it was
	expect("no current device", icon_draw_depth(m, 8, 0, WIN, RECT), 8);
	expect("device handle outside memory", icon_draw_depth(m, 8, 0xfffffff0, WIN, RECT), 8);
	expect("no port", icon_draw_depth(m, 8, MAIN, 0, RECT), 8);
	expect("no rectangle", icon_draw_depth(m, 8, MAIN, WIN, 0), 8);
	m.w32(OTHER, 0x7ffffff0);
	expect("device list into nowhere", icon_draw_depth(m, 8, MAIN, WIN, RECT), 8);
	m.w32(OTHER, OTHER + 8);
	m.w32(OTHER + 8 + 30, OTHER);	// A list that loops
	expect("device list that loops", icon_draw_depth(m, 8, MAIN, WIN, RECT), 32);

	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
