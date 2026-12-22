/*
 *  test_guest.cpp - Check the readers of the guest's window tree, menus and device list
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Without arguments: trees, menu save areas and device lists built by hand
 *  in a fake guest memory, good and broken. With "--fixture": a memory image
 *  and the windows expected of it on standard input, as fixture_mem.py makes
 *  them from a captured tree (tools/guestwin/fixtures):
 *    m ADDR HEX                 bytes of guest memory
 *    w ADDR LAYER FLOATING TOP LEFT BOTTOM RIGHT CONTENT_TOP HILITED TITLEHEX REGIONHEX
 *  Run through tests/seamless/run.sh.
 */

#include "fake_guest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <iostream>
#include <sstream>

using namespace seamless;

static int fails = 0;
static int checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAILED: %s\n", what);
		fails++;
	}
}

static std::vector<uint32> vec(uint32 a = 0, uint32 b = 0, uint32 c = 0, uint32 d = 0)
{
	std::vector<uint32> v;
	if (a) v.push_back(a);
	if (b) v.push_back(b);
	if (c) v.push_back(c);
	if (d) v.push_back(d);
	return v;
}

// The tree of a guest with a floating palette and two applications:
//   root
//     floats (layer)        palette
//     apps (layer)
//       app1 (layer)        w1 (front, hilited), hidden, w2
//       app2 (layer)        w3, empty (a window with an empty region)
//       app3 (layer, invisible)   w4
struct Tree {
	FakeGuest g;
	uint32 root, floats, apps, app1, app2, app3, palette, w1, hidden, w2, w3, empty, w4;
	Tree()
	{
		root = g.layer(0);
		floats = g.layer(root);
		apps = g.layer(root);
		app1 = g.layer(apps);
		app2 = g.layer(apps);
		app3 = g.layer(apps, false);
		palette = g.window(FakeGuest::rect_region(700, 0, 724, 400), 0, "");
		w1 = g.window(FakeGuest::rect_region(40, 10, 300, 400), 22, "Caf\x8e", true, true);
		hidden = g.window(FakeGuest::rect_region(0, 0, 50, 50), 22, "hidden", false);
		w2 = g.window(FakeGuest::rect_region(100, 200, 500, 640), 22, "Two");
		w3 = g.window(FakeGuest::rect_region(-20, -30, 200, 100), 19, "Off the corner");
		empty = g.window(FakeGuest::rect_region(0, 0, 0, 0), 0, "Desktop");
		w4 = g.window(FakeGuest::rect_region(5, 5, 50, 50), 22, "Unseen");
		g.link(root, vec(floats, apps));
		g.link(floats, vec(palette));
		g.link(apps, vec(app1, app2, app3));
		g.link(app1, vec(w1, hidden, w2));
		g.link(app2, vec(w3, empty));
		g.link(app3, vec(w4));
		g.w32(LM_LayerPtr, app2 | 0x80000000);		// Any layer will do, flag bit and all
	}
};

static void test_tree(void)
{
	Tree t;
	std::vector<Window> ws;
	check(ReadWindowTree(t.g, ws), "a good tree is read");
	check(ws.size() == 4, "the visible windows with something to show, and no others");
	if (ws.size() != 4)
		return;
	check(ws[0].addr == t.palette && ws[1].addr == t.w1 && ws[2].addr == t.w2 && ws[3].addr == t.w3, "front to back");
	check(ws[0].floating && !ws[1].floating && !ws[2].floating && !ws[3].floating, "only the first layer under the root floats");
	check(ws[0].app_layer == t.floats && ws[1].app_layer == t.app1 && ws[2].app_layer == t.app1 && ws[3].app_layer == t.app2, "each window's layer");
	check(ws[1].hilited && !ws[2].hilited, "hilited");
	check(ws[1].top == 40 && ws[1].left == 10 && ws[1].bottom == 300 && ws[1].right == 400, "bounds");
	check(ws[3].top == -20 && ws[3].left == -30, "bounds off the screen's corner are negative");
	check(ws[1].content_top == 62 && ws[0].content_top == 700 && ws[3].content_top == -1, "the content region's top");
	check(ws[1].title == "Caf\x8e" && ws[0].title.empty() && ws[3].title == "Off the corner", "titles, MacRoman as they are");
	check(ws[2].region == FakeGuest::rect_region(100, 200, 500, 640), "the structure region's bytes");
	check(FrontLayer(ws) == t.app1, "the front application's layer is the first window's that does not float");
	check(FrontLayer(std::vector<Window>(ws.begin(), ws.begin() + 1)) == 0, "no front layer with floating windows alone");

	// From any layer, the same tree
	std::vector<Window> again;
	t.g.w32(LM_LayerPtr, t.root);
	check(ReadWindowTree(t.g, again) && again.size() == 4 && again[3].addr == t.w3, "from the root layer");
	t.g.w32(LM_LayerPtr, t.app3);
	check(ReadWindowTree(t.g, again) && again.size() == 4, "from a layer that is not visible");
}

static void test_tree_details(void)
{
	std::vector<Window> ws;
	{
		// A content region whose top lies outside the window does not count
		Tree t;
		const uint32 cont = t.g.handle(FakeGuest::rect_region(900, 10, 950, 400));
		t.g.w32(t.w1 + 0x76, cont);
		check(ReadWindowTree(t.g, ws) && ws[1].content_top == 40, "a content region outside the window: the window's top");
		t.g.w32(t.w1 + 0x76, 0);
		check(ReadWindowTree(t.g, ws) && ws[1].content_top == 40, "no content region: the window's top");
		t.g.w32(t.w1 + 0x76, 0x7ff00000);
		check(ReadWindowTree(t.g, ws) && ws.size() == 4 && ws[1].content_top == 40, "a content region handle into nowhere: the window's top, the tree still good");
	}
	{
		// A window whose region cannot be read is left out, the others stay
		Tree t;
		t.g.w32(t.w1 + 0x72, 0x7ff00000);
		check(ReadWindowTree(t.g, ws) && ws.size() == 3 && ws[1].addr == t.w2, "a structure region handle into nowhere: that window left out");
		t.g.w32(t.w1 + 0x72, 0);
		check(ReadWindowTree(t.g, ws) && ws.size() == 3, "no structure region: left out");
		std::vector<uint8> big = FakeGuest::rect_region(0, 0, 10, 10);
		big[0] = 0x40; big[1] = 0x02;				// 16386 bytes: over the limit
		t.g.w32(t.w1 + 0x72, t.g.handle(big));
		check(ReadWindowTree(t.g, ws) && ws.size() == 3, "a region over 16384 bytes: left out");
		std::vector<uint8> small = FakeGuest::rect_region(0, 0, 10, 10);
		small[1] = 8;
		t.g.w32(t.w1 + 0x72, t.g.handle(small));
		check(ReadWindowTree(t.g, ws) && ws.size() == 3, "a region under 10 bytes: left out");
	}
	{
		// A region with rows: taken whole
		Tree t;
		const uint8 l_shape[] = { 0, 36, 0, 10, 0, 10, 0, 30, 0, 30,
			0, 10, 0, 10, 0, 30, 0x7f, 0xff,
			0, 20, 0, 20, 0, 30, 0x7f, 0xff,
			0, 30, 0, 10, 0, 20, 0x7f, 0xff, 0x7f, 0xff };
		const std::vector<uint8> rgn(l_shape, l_shape + sizeof(l_shape));
		t.g.w32(t.w2 + 0x72, t.g.handle(rgn));
		check(ReadWindowTree(t.g, ws) && ws[2].region == rgn && ws[2].top == 10 && ws[2].right == 30, "a region with rows");
	}
	{
		// Titles: no handle, a handle to nothing, 255 characters
		Tree t;
		t.g.w32(t.w1 + 0x86, 0);
		check(ReadWindowTree(t.g, ws) && ws[1].title.empty(), "no title handle");
		std::vector<uint8> longest(256, 'x');
		longest[0] = 255;
		t.g.w32(t.w1 + 0x86, t.g.handle(longest));
		check(ReadWindowTree(t.g, ws) && ws[1].title == std::string(255, 'x'), "a title of 255 characters");
		// A title that runs off the end of memory is left out, the window kept
		const uint32 edge = 0x20000000 - FakeGuest::PAGE;
		t.g.w8(edge + FakeGuest::PAGE - 1, 5);
		const uint32 h = t.g.alloc(4);
		t.g.w32(h, edge + FakeGuest::PAGE - 1);
		t.g.w32(t.w1 + 0x86, h);
		check(ReadWindowTree(t.g, ws) && ws.size() == 4 && ws[1].title.empty(), "a title cut off by the end of memory");
		t.g.w32(h, 0x7ff00000);
		check(!ReadWindowTree(t.g, ws), "a title pointer into nowhere: the tree is not trusted");
	}
}

static void test_tree_broken(void)
{
	std::vector<Window> ws(1), kept;
	ws[0].addr = 0x1234;
	kept = ws;
	struct Same { static bool as(const std::vector<Window> &a, const std::vector<Window> &b) { return a.size() == b.size() && a[0].addr == b[0].addr; } };
	{
		Tree t;
		t.g.w32(LM_LayerPtr, 0);
		check(!ReadWindowTree(t.g, ws) && Same::as(ws, kept), "no layer pointer: false, and the list untouched");
		t.g.w32(LM_LayerPtr, 0x7ff00000);
		check(!ReadWindowTree(t.g, ws), "a layer pointer into nowhere");
		t.g.w32(LM_LayerPtr, t.w1);
		check(!ReadWindowTree(t.g, ws), "a layer pointer to a window");
	}
	{
		Tree t;
		t.g.w32(t.apps + 0x82, t.w1);
		check(!ReadWindowTree(t.g, ws), "a parent that is no layer");
		t.g.w32(t.apps + 0x82, t.app2);
		t.g.reads = 0;
		check(!ReadWindowTree(t.g, ws) && t.g.reads < 100, "parents that go round");
	}
	{
		Tree t;
		t.g.w32(t.w2 + 0x90, t.w1);
		t.g.reads = 0;
		check(!ReadWindowTree(t.g, ws) && t.g.reads < 20000 && Same::as(ws, kept), "siblings that go round: given up after 512 records");
	}
	{
		Tree t;
		t.g.w32(t.app2 + 0x94, t.apps);
		t.g.reads = 0;
		check(!ReadWindowTree(t.g, ws) && t.g.reads < 20000, "a layer under itself: given up");
	}
	{
		Tree t;
		t.g.w32(t.w1 + 0x90, 0x7ff00000);
		check(!ReadWindowTree(t.g, ws), "a sibling pointer into nowhere");
		t.g.w32(t.w1 + 0x90, 0x2ff0);				// The record would run past the end of low memory
		check(!ReadWindowTree(t.g, ws), "a record across the end of low memory");
	}
	{
		// A window eight records under the root is read, one nine under it is not
		FakeGuest g;
		const uint32 root = g.layer(0);
		uint32 at = root;
		for (int i = 0; i < 7; i++) {
			const uint32 l = g.layer(at);
			g.link(at, vec(l));
			at = l;
		}
		const uint32 w = g.window(FakeGuest::rect_region(0, 0, 10, 10), 0, "deep");
		g.link(at, vec(w));
		g.w32(LM_LayerPtr, root);
		check(ReadWindowTree(g, ws) && ws.size() == 1 && ws[0].addr == w && ws[0].floating, "a window under seven layers below the root");
		const uint32 l = g.layer(at);
		g.link(at, vec(l));
		g.link(l, vec(w));
		check(!ReadWindowTree(g, ws), "a window under eight layers below the root: given up");
	}
	{
		// 511 windows and their layer are within the limit; one more is not
		FakeGuest g;
		const uint32 root = g.layer(0);
		std::vector<uint32> kids;
		for (int i = 0; i < 511; i++)
			kids.push_back(g.window(FakeGuest::rect_region(i, 0, i + 10, 10), 0, ""));
		g.link(root, kids);
		g.w32(LM_LayerPtr, root);
		check(ReadWindowTree(g, ws) && ws.size() == 511, "512 records");
		kids.push_back(g.window(FakeGuest::rect_region(0, 0, 10, 10), 0, ""));
		g.link(root, kids);
		check(!ReadWindowTree(g, ws), "513 records: given up");
	}
}

static void menu_entry(FakeGuest &g, uint32 p, int n, int top, int left, int bottom, int right)
{
	g.w16(p + 28 * n, top); g.w16(p + 28 * n + 2, left); g.w16(p + 28 * n + 4, bottom); g.w16(p + 28 * n + 6, right);
}

static void test_menus(void)
{
	std::vector<MenuRect> ms(3);
	FakeGuest g;
	ReadMenuRects(g, ms);
	check(ms.empty(), "no save area: no menus");
	const uint32 p = g.alloc(28 * 20), h = g.alloc(4);
	g.w32(h, p);
	g.w32(LM_MBSaveLoc, h);
	ReadMenuRects(g, ms);
	check(ms.empty(), "offset 0: no menu open");
	menu_entry(g, p, 1, 20, 40, 200, 180);
	menu_entry(g, p, 2, 60, 178, 160, 300);
	g.w16(p, 28);
	ReadMenuRects(g, ms);
	check(ms.size() == 1 && ms[0].top == 20 && ms[0].left == 40 && ms[0].bottom == 200 && ms[0].right == 180, "one menu");
	g.w16(p, 56);
	ReadMenuRects(g, ms);
	check(ms.size() == 2 && ms[1].left == 178 && ms[1].right == 300, "a menu and its submenu, outermost first");
	menu_entry(g, p, 1, 20, 40, 20, 180);
	ReadMenuRects(g, ms);
	check(ms.size() == 1 && ms[0].left == 178, "an empty rectangle is left out");
	g.w16(p, 57);
	ReadMenuRects(g, ms);
	check(ms.empty(), "an offset that is no multiple of 28");
	g.w16(p, 28 * 17);
	ReadMenuRects(g, ms);
	check(ms.empty(), "more than 16 menus");
	g.w16(p, 28 * 16);
	ReadMenuRects(g, ms);
	check(ms.size() == 1, "16 entries, 15 of them empty");
	g.w32(h, 0x7ff00000);
	ReadMenuRects(g, ms);
	check(ms.empty(), "a save area into nowhere");
	g.w32(LM_MBSaveLoc, 0x7ff00000);
	ReadMenuRects(g, ms);
	check(ms.empty(), "a handle into nowhere");
}

// A device: handle, record, pixel map handle and pixel map. Returns the handle.
static uint32 device(FakeGuest &g, int refnum, uint16 flags, int top, int left, int bottom, int right, uint32 base, int row_bytes, int depth)
{
	const uint32 rec = g.alloc(64), h = g.alloc(4), pm = g.alloc(50), pmh = g.alloc(4);
	g.w32(h, rec);
	g.w32(pmh, pm);
	g.w16(rec, (uint16)refnum);
	g.w16(rec + 20, flags);
	g.w32(rec + 22, pmh);
	g.w16(rec + 34, top); g.w16(rec + 36, left); g.w16(rec + 38, bottom); g.w16(rec + 40, right);
	g.w32(pm, base);
	g.w16(pm + 4, 0x8000 | row_bytes);
	g.w16(pm + 32, depth);
	return h;
}

static void test_devices(void)
{
	std::vector<GuestDisplay> ds(2);
	FakeGuest g;
	check(!ReadDeviceList(g, ds) && ds.empty(), "no device list");
	const uint32 a = device(g, -51, 0xa801, 0, 0, 768, 1024, 0xa0000000, 4096, 32);
	const uint32 b = device(g, -52, 0x2001, -100, 1024, 500, 1824, 0xa1000000, 800, 8);
	g.w32(LM_DeviceList, a);
	g.w32(LM_MainDevice, a);
	// Link a -> b
	{
		uint8 p[4];
		g.Read(a, p, 4);
		const uint32 rec = ((uint32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
		g.w32(rec + 30, b);
	}
	check(ReadDeviceList(g, ds) && ds.size() == 2, "two devices");
	if (ds.size() == 2) {
		check(ds[0].refnum == -51 && ds[0].main && ds[0].active && ds[0].right == 1024 && ds[0].bottom == 768, "the main device");
		check(ds[0].base == 0xa0000000 && ds[0].row_bytes == 4096 && ds[0].depth == 32, "its pixel map: base outside RAM, row bytes without the flag bits");
		check(ds[1].refnum == -52 && !ds[1].main && !ds[1].active && ds[1].top == -100 && ds[1].left == 1024 && ds[1].depth == 8, "the second device");
	}
	g.w32(LM_MainDevice, b);
	check(ReadDeviceList(g, ds) && !ds[0].main && ds[1].main, "the main device is the one low memory names");
	// A list that goes round ends after 16
	{
		uint8 p[4];
		g.Read(b, p, 4);
		const uint32 rec = ((uint32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
		g.w32(rec + 30, a);
		check(ReadDeviceList(g, ds) && ds.size() == 16, "a list that goes round: 16 devices and no more");
		g.w32(rec + 30, 0x7ff00000);
		check(!ReadDeviceList(g, ds), "a next handle into nowhere");
		g.w32(rec + 30, 0);
		g.w32(rec + 22, 0);
		check(ReadDeviceList(g, ds) && ds[1].base == 0 && ds[1].row_bytes == 0 && ds[1].depth == 0, "a device without a pixel map");
		g.w32(rec + 22, 0x7ff00000);
		check(!ReadDeviceList(g, ds), "a pixel map handle into nowhere");
	}
	const uint32 nothing = g.alloc(4);
	g.w32(LM_DeviceList, nothing);
	check(!ReadDeviceList(g, ds), "a handle to nothing");
}

static std::vector<uint8> unhex(const std::string &s)
{
	std::vector<uint8> v;
	if (s == "-")
		return v;
	for (size_t i = 0; i + 1 < s.size(); i += 2)
		v.push_back((uint8)strtoul(s.substr(i, 2).c_str(), NULL, 16));
	return v;
}

static int fixture(void)
{
	FakeGuest g;
	std::vector<Window> want, got;
	std::string line;
	while (std::getline(std::cin, line)) {
		std::istringstream in(line);
		std::string kind, hex, title;
		in >> kind;
		if (kind == "m") {
			unsigned long addr;
			in >> addr >> hex;
			g.bytes((uint32)addr, unhex(hex));
		} else if (kind == "w") {
			Window w;
			unsigned long addr, layer;
			int fl, top, left, bottom, right, ct, hil;
			in >> addr >> layer >> fl >> top >> left >> bottom >> right >> ct >> hil >> title >> hex;
			w.addr = (uint32)addr; w.app_layer = (uint32)layer; w.floating = fl != 0; w.hilited = hil != 0;
			w.top = top; w.left = left; w.bottom = bottom; w.right = right; w.content_top = ct;
			const std::vector<uint8> t = unhex(title);
			w.title.assign(t.begin(), t.end());
			w.region = unhex(hex);
			want.push_back(w);
		}
	}
	if (!ReadWindowTree(g, got)) {
		printf("FAILED: the tree was not read\n");
		return 1;
	}
	int bad = got.size() != want.size();
	for (size_t i = 0; i < got.size() && i < want.size(); i++) {
		const Window &a = got[i], &b = want[i];
		if (a.addr != b.addr || a.app_layer != b.app_layer || a.floating != b.floating || a.hilited != b.hilited
			|| a.top != b.top || a.left != b.left || a.bottom != b.bottom || a.right != b.right
			|| a.content_top != b.content_top || a.title != b.title || a.region != b.region) {
			printf("FAILED: window %d (%08x, expected %08x) differs\n", (int)i, a.addr, b.addr);
			bad++;
		}
	}
	printf("%d windows read, %d expected, %d differ\n", (int)got.size(), (int)want.size(), bad);
	printf(bad || got.empty() ? "FAILED\n" : "ok\n");
	return bad || got.empty();
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--fixture"))
		return fixture();
	test_tree();
	test_tree_details();
	test_tree_broken();
	test_menus();
	test_devices();
	printf("%d checks, %d failed\n", checks, fails);
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
