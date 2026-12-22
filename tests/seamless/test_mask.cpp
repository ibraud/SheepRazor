/*
 *  test_mask.cpp - Check the base mask and owner map made from a scene
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  BuildBaseMask, SceneSignature, ToCanvas and ClipToCanvas on scenes made
 *  by hand. Run through tests/seamless/run.sh.
 */

#include "../../SheepRazor/src/seamless/seamless_mask.h"

#include <stdio.h>
#include <string.h>

using namespace seamless;

static int fails = 0, checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAILED: %s\n", what);
		fails++;
	}
}

static std::vector<uint8> rect_region(int top, int left, int bottom, int right)
{
	const int v[5] = { 10, top, left, bottom, right };
	std::vector<uint8> r;
	for (int i = 0; i < 5; i++) { r.push_back((uint8)(v[i] >> 8)); r.push_back((uint8)v[i]); }
	return r;
}

static Window window(uint32 addr, int top, int left, int bottom, int right)
{
	Window w;
	w.addr = addr; w.app_layer = 1;
	w.top = top; w.left = left; w.bottom = bottom; w.right = right; w.content_top = top;
	w.hilited = false; w.floating = false;
	w.region = rect_region(top, left, bottom, right);
	return w;
}

const int W = 64, H = 48;

struct Scene {
	std::vector<Window> windows;
	std::vector<MenuRect> menus;
	std::vector<uint8> base;
	std::vector<uint16> owner;
	MaskScene s;
	Scene() : base(W * H, 0x55), owner(W * H, 0x5555)
	{
		const MaskScene init = { W, H, &windows, &menus, 0, NULL, false, false };
		s = init;
	}
	void build(void) { BuildBaseMask(s, &base[0], &owner[0]); }
	int m(int x, int y) const { return base[y * W + x]; }
	int o(int x, int y) const { return owner[y * W + x]; }
	// Pixels of the mask that are set, and how many of those lie in a rectangle
	int set(void) const { int n = 0; for (int i = 0; i < W * H; i++) n += base[i] != 0; return n; }
	int set_in(int top, int left, int bottom, int right) const
	{
		int n = 0;
		for (int y = top; y < bottom; y++)
			for (int x = left; x < right; x++)
				n += base[y * W + x] != 0;
		return n;
	}
	int owned_by(int id) const { int n = 0; for (int i = 0; i < W * H; i++) n += owner[i] == id; return n; }
};

static void test_build(void)
{
	{
		Scene sc;
		sc.build();
		check(sc.set() == 0 && sc.owned_by(0) == W * H, "nothing shown: both cleared");
	}
	{
		// Two windows that overlap: the front one owns the overlap
		Scene sc;
		sc.windows.push_back(window(0x100, 10, 10, 30, 40));
		sc.windows.push_back(window(0x200, 20, 30, 44, 60));
		sc.build();
		check(sc.owned_by(1) == 20 * 30, "the front window owns all of its region");
		check(sc.owned_by(2) == 24 * 30 - 10 * 10, "the window behind owns what the front one leaves");
		check(sc.o(35, 25) == 1 && sc.o(45, 25) == 2 && sc.o(5, 5) == 0, "owners at three points");
		check(sc.set() == 20 * 30 + 24 * 30 - 10 * 10 && sc.m(35, 25) == 0xff && sc.m(5, 5) == 0, "the mask is the windows' union");

		// Per-window mode: the same owners, and no window in the mask
		sc.s.per_window = true;
		sc.build();
		check(sc.set() == 0, "per-window mode leaves the windows out of the mask");
		check(sc.owned_by(1) == 600 && sc.owned_by(2) == 620, "and keeps the owner map");

		// The menu bar, on the canvas's top rows
		sc.s.mbar_height = 20;
		sc.build();
		check(sc.set() == 20 * W && sc.set_in(0, 0, 20, W) == 20 * W, "the menu bar's rows, across the canvas");
		check(sc.o(15, 15) == 1, "a window under the menu bar still owns its pixels");

		// The desktop shown: everything
		sc.s.show_desktop = true;
		sc.build();
		check(sc.set() == W * H && sc.owned_by(1) == 600, "the desktop shown: all of the mask, owners as before");
	}
	{
		// Windows partly and wholly off the canvas
		Scene sc;
		sc.windows.push_back(window(0x100, -10, -10, 10, 10));
		sc.windows.push_back(window(0x200, 40, 50, 100, 100));
		sc.windows.push_back(window(0x300, 100, 100, 200, 200));
		sc.build();
		check(sc.owned_by(1) == 100 && sc.owned_by(2) == 8 * 14 && sc.owned_by(3) == 0, "windows are cut to the canvas");
		check(sc.set() == 100 + 112, "and so is the mask");
	}
	{
		// A window whose region has rows (an L), in front of a rectangle
		Scene sc;
		Window l = window(0x100, 10, 10, 30, 30);
		const uint8 l_shape[] = { 0, 36, 0, 10, 0, 10, 0, 30, 0, 30,
			0, 10, 0, 10, 0, 30, 0x7f, 0xff,
			0, 20, 0, 20, 0, 30, 0x7f, 0xff,
			0, 30, 0, 10, 0, 20, 0x7f, 0xff, 0x7f, 0xff };
		l.region.assign(l_shape, l_shape + sizeof(l_shape));
		sc.windows.push_back(l);
		sc.windows.push_back(window(0x200, 10, 10, 30, 30));
		sc.build();
		check(sc.owned_by(1) == 10 * 20 + 10 * 10 && sc.owned_by(2) == 10 * 10, "the window behind shows through the front one's notch");
		check(sc.o(25, 25) == 2 && sc.o(15, 25) == 1 && sc.o(25, 15) == 1, "owners in the notch and beside it");
	}
	{
		// Menus: the rectangle with a pixel of frame and two of shadow
		Scene sc;
		const MenuRect m = { 10, 20, 30, 40 };
		sc.menus.push_back(m);
		sc.build();
		check(sc.set() == 23 * 23 && sc.set_in(9, 19, 32, 42) == 23 * 23, "a menu: one pixel more above and left, two below and right");
		check(sc.owned_by(0) == W * H, "a menu has no owner");
		const MenuRect edge = { 40, 50, 60, 70 };
		sc.menus[0] = edge;
		sc.build();
		check(sc.set() == 9 * 15, "a menu off the canvas's corner is cut to it");
	}
	{
		// The menu bar is on the main display, wherever that is on the canvas
		Scene sc;
		const Display main = { 16, 8, 32, 24, 0, 0 };
		sc.s.main = &main;
		sc.s.mbar_height = 5;
		sc.build();
		check(sc.set() == 5 * 32 && sc.set_in(8, 16, 13, 48) == 5 * 32, "the menu bar on a main display that is not at the canvas's corner");
	}
}

static void test_signature(void)
{
	std::vector<Window> ws;
	std::vector<MenuRect> ms;
	std::vector<Display> ds;
	ws.push_back(window(0x100, 10, 10, 30, 40));
	ws.push_back(window(0x200, 20, 30, 44, 60));
	const uint32 s0 = SceneSignature(ws, ms, 20, ds);
	check(SceneSignature(ws, ms, 20, ds) == s0, "the same scene: the same number");
	std::vector<Window> other = ws;
	other[0].title = "renamed"; other[0].hilited = true;
	check(SceneSignature(other, ms, 20, ds) == s0, "a title or the highlight does not change the mask, nor the number");
	other = ws; other[1].region = rect_region(20, 30, 44, 61);
	check(SceneSignature(other, ms, 20, ds) != s0, "a region one pixel wider");
	other = ws; other[0].addr = 0x300;
	check(SceneSignature(other, ms, 20, ds) != s0, "another window with the same region");
	other = ws; std::swap(other[0], other[1]);
	check(SceneSignature(other, ms, 20, ds) != s0, "the windows in the other order");
	other = ws; other.pop_back();
	check(SceneSignature(other, ms, 20, ds) != s0, "a window fewer");
	check(SceneSignature(ws, ms, 0, ds) != s0, "the menu bar's height");
	const MenuRect m = { 10, 20, 30, 40 };
	ms.push_back(m);
	const uint32 s1 = SceneSignature(ws, ms, 20, ds);
	check(s1 != s0, "a menu open");
	ms[0].right = 41;
	check(SceneSignature(ws, ms, 20, ds) != s1, "a menu wider");
	ms.clear();
	const Display d = { 0, 0, 640, 480, 100, 50 };
	ds.push_back(d);
	const uint32 s2 = SceneSignature(ws, ms, 20, ds);
	check(s2 != s0, "displays set");
	ds[0].host_x = 101;
	check(SceneSignature(ws, ms, 20, ds) != s2, "a display somewhere else on the host");
}

static void test_canvas(void)
{
	std::vector<Window> ws;
	ws.push_back(window(0x100, 10, -500, 30, -400));
	ws[0].content_top = 12;
	std::vector<Window> same = ws;
	ToCanvas(same, 0, 0);
	check(same[0].left == -500 && same[0].region == ws[0].region, "origin 0,0: as they are");
	ToCanvas(ws, -640, -100);
	check(ws[0].top == 110 && ws[0].bottom == 130 && ws[0].left == 140 && ws[0].right == 240 && ws[0].content_top == 112, "a window left of the main display, on the canvas");
	check(ws[0].region == rect_region(110, 140, 130, 240), "its region moved with it");
	std::vector<MenuRect> ms;
	const MenuRect m = { 20, -600, 200, -500 };
	ms.push_back(m);
	ToCanvas(ms, -640, -100);
	check(ms[0].top == 120 && ms[0].left == 40 && ms[0].bottom == 300 && ms[0].right == 140, "a menu, on the canvas");

	int x0, y0, x1, y1;
	const Rect in = { 10, 20, 30, 40 };
	check(ClipToCanvas(in, 100, 100, x0, y0, x1, y1) && x0 == 10 && y0 == 20 && x1 == 40 && y1 == 60, "a rectangle on the canvas");
	const Rect over = { -5, -6, 200, 300 };
	check(ClipToCanvas(over, 100, 80, x0, y0, x1, y1) && x0 == 0 && y0 == 0 && x1 == 100 && y1 == 80, "one larger than the canvas");
	const Rect none = { 10, 20, 0, 40 }, off = { 100, 20, 10, 10 }, neg = { -20, 5, 10, 10 }, flat = { 5, 5, 10, -1 };
	check(!ClipToCanvas(none, 100, 100, x0, y0, x1, y1), "an empty rectangle");
	check(!ClipToCanvas(off, 100, 100, x0, y0, x1, y1) && !ClipToCanvas(neg, 100, 100, x0, y0, x1, y1), "one off the canvas");
	check(!ClipToCanvas(flat, 100, 100, x0, y0, x1, y1), "one of negative height");
}

int main(void)
{
	test_build();
	test_signature();
	test_canvas();
	printf("%d checks, %d failed\n", checks, fails);
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
