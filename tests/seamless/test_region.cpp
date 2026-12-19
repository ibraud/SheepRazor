/*
 *  test_region.cpp - Check the QuickDraw region rasteriser against captured data
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Reads region hex strings, one per line, on standard input: first a
 *  layer's structure region, then the structure regions of every visible
 *  window in that layer. The Window Manager keeps a layer's region equal to
 *  the union of its windows, so rasterising both sides must give the same
 *  pixels. Run through tests/seamless/run.sh.
 */

#define SEAMLESS_NO_GUEST 1
#include "../../SheepRazor/src/seamless/seamless.cpp"

#include <stdio.h>
#include <string>
#include <iostream>

static const int W = 4096, H = 2304;

static void mark(void *ctx, int y, int x0, int x1)
{
	memset((uint8 *)ctx + (size_t)y * W + x0, 1, x1 - x0);
}

static std::vector<uint8> unhex(const std::string &s)
{
	std::vector<uint8> v;
	for (size_t i = 0; i + 1 < s.size(); i += 2)
		v.push_back((uint8)strtoul(s.substr(i, 2).c_str(), NULL, 16));
	return v;
}

// Apply a raise plan to a host stack that also holds other applications'
// windows (ids >= 100), and return the result front to back.
static std::vector<uint32> apply(std::vector<uint32> stack, const std::vector<uint32> &raise)
{
	for (size_t i = 0; i < raise.size(); i++) {
		for (size_t j = 0; j < stack.size(); j++)
			if (stack[j] == raise[i]) { stack.erase(stack.begin() + j); break; }
		stack.insert(stack.begin(), raise[i]);
	}
	return stack;
}

static std::vector<uint32> ours(const std::vector<uint32> &stack)
{
	std::vector<uint32> v;
	for (size_t i = 0; i < stack.size(); i++)
		if (stack[i] < 100) v.push_back(stack[i]);
	return v;
}

static std::vector<uint32> vec(const char *s)		// "1 2 100 3"
{
	std::vector<uint32> v;
	char *end;
	for (const char *p = s; *p; p = end) {
		unsigned long n = strtoul(p, &end, 10);
		if (end == p) break;
		v.push_back((uint32)n);
	}
	return v;
}

static int test_raises(void)
{
	struct Case { const char *host, *want; int max_raises; };
	const Case cases[] = {
		{ "1 2 3", "1 2 3", 0 },				// Nothing to do
		{ "1 100 2 3", "2 1 3", 1 },			// Back window selected
		{ "1 2 100 3 4", "3 4 1 2", 2 },		// Application brought forward
		{ "1 2 3", "3 2 1", 2 },				// Reversed
		{ "1 100 2", "1 2 5", 3 },				// New window at the back
		{ "1 2", "5 1 2", 1 },					// New window in front
		{ "1 2 3", "1 3", 0 },					// Window closed
		{ "", "1 2", 2 },
	};
	int fails = 0;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		std::vector<uint32> host = vec(cases[i].host), want = vec(cases[i].want);
		std::vector<uint32> have = ours(host);
		std::vector<uint32> raise = seamless::PlanRaises(have, want);
		// New windows start somewhere in the stack; put them at the back
		for (size_t j = 0; j < want.size(); j++) {
			bool found = false;
			for (size_t m = 0; m < host.size(); m++) found |= host[m] == want[j];
			if (!found) host.push_back(want[j]);
		}
		// Closed windows leave the stack
		std::vector<uint32> kept;
		for (size_t m = 0; m < host.size(); m++) {
			bool wanted = host[m] >= 100;
			for (size_t j = 0; j < want.size(); j++) wanted |= host[m] == want[j];
			if (wanted) kept.push_back(host[m]);
		}
		std::vector<uint32> result = ours(apply(kept, raise));
		if (result != want || (int)raise.size() > cases[i].max_raises) {
			printf("FAIL: raises case %zu (host '%s', want '%s'): %zu raises\n", i, cases[i].host, cases[i].want, raise.size());
			fails++;
		}
	}
	// A region moved: an L shape, rows 10..20 x 10..30 and rows 20..30 x 10..20
	{
		static const int16 l[] = { 0, 10, 10, 30, 30,  10, 10, 30, 0x7fff,  20, 20, 30, 0x7fff,  30, 10, 20, 0x7fff,  0x7fff };
		std::vector<uint8> r;
		for (size_t i = 0; i < sizeof(l) / sizeof(l[0]); i++) {
			r.push_back((uint8)(l[i] >> 8));
			r.push_back((uint8)l[i]);
		}
		r[0] = (uint8)(r.size() >> 8); r[1] = (uint8)r.size();
		struct Count { static void span(void *ctx, int y, int x0, int x1) { int *c = (int *)ctx; c[0] += x1 - x0; c[1] += (x1 - x0) * y; c[2] += (x1 - x0) * (x0 + x1 - 1) / 2; } };
		int a[3] = { 0, 0, 0 }, b[3] = { 0, 0, 0 };
		const bool ok1 = seamless::RasteriseRegion(&r[0], r.size(), 4000, 4000, Count::span, a);
		seamless::OffsetRegion(r, 1280, 300);
		const bool ok2 = seamless::RasteriseRegion(&r[0], r.size(), 4000, 4000, Count::span, b);
		// Same area; the sums of y and of x grow by the offset times the area
		if (!ok1 || !ok2 || a[0] != 300 || b[0] != a[0] || b[1] != a[1] + 300 * a[0] || b[2] != a[2] + 1280 * a[0]) {
			printf("FAIL: region offset (%d %d %d -> %d %d %d)\n", a[0], a[1], a[2], b[0], b[1], b[2]);
			fails++;
		}
	}
	// Text conversion
	if (seamless::MacRomanToUTF8("Caf\x8e \xa5 \xaa") != "Caf\xc3\xa9 \xe2\x80\xa2 \xe2\x84\xa2") {
		printf("FAIL: MacRoman conversion\n");
		fails++;
	}
	return fails;
}

// Desktop mode for full-screen programs: AutoDesktop fed a timeline of the
// guest's menu bar, hidden or shown, one tick at a time. Desktop mode
// follows what it says at once; the user may turn it on or off between.
struct AutoSim {
	seamless::AutoDesktop a;
	bool desktop;
	int ons, offs;
	AutoSim() : desktop(false), ons(0), offs(0) {}
	void run(int ticks, bool hidden, bool settled = true)
	{
		for (int i = 0; i < ticks; i++) {
			const int d = a.Tick(hidden, desktop, settled);
			if (d > 0) { desktop = true; ons++; }
			if (d < 0) { desktop = false; offs++; }
		}
	}
};

static int test_auto_desktop(void)
{
	int fails = 0;
	#define AUTO_CHECK(cond, what) do { if (!(cond)) { printf("FAIL: auto desktop: %s\n", what); fails++; } } while (0)
	{	// The Quake III demo: menu bar hidden for the game; at quit back
		// for 46 ms (3 ticks), hidden again for about a second, then back
		AutoSim s;
		s.run(600, false);
		s.run(29, true);
		AUTO_CHECK(!s.desktop, "on before half a second");
		s.run(1, true);
		AUTO_CHECK(s.desktop && s.a.Owned(), "not on after half a second");
		s.run(1750, true);
		s.run(3, false);
		s.run(62, true);
		AUTO_CHECK(s.desktop && s.offs == 0, "the 46 ms blip at quit turned it off");
		s.run(89, false);
		AUTO_CHECK(s.desktop, "off before a second and a half");
		s.run(1, false);
		AUTO_CHECK(!s.desktop && s.ons == 1 && s.offs == 1, "not off after a second and a half");
	}
	{	// A blip of hidden: nothing
		AutoSim s;
		s.run(3, true);
		s.run(300, false);
		AUTO_CHECK(s.ons == 0, "a 3-tick hide turned it on");
	}
	{	// On by hand before the program, or during the wait: never turned off
		AutoSim s;
		s.desktop = true;
		s.run(300, true);
		s.run(300, false);
		AUTO_CHECK(s.desktop && s.ons == 0 && s.offs == 0, "turned off a desktop mode the user had on");
		AutoSim t;
		t.run(10, true);
		t.desktop = true;
		t.run(300, true);
		t.run(300, false);
		AUTO_CHECK(t.desktop && t.ons == 0 && t.offs == 0, "turned off a desktop mode the user put on during the wait");
	}
	{	// Turned off by hand during the program: stays off until the menu
		// bar is back; the next program gets it again
		AutoSim s;
		s.run(30, true);
		s.desktop = false;
		s.run(600, true);
		AUTO_CHECK(!s.desktop && s.ons == 1, "back on after the user turned it off");
		s.run(3, false);
		s.run(100, true);
		AUTO_CHECK(!s.desktop && s.ons == 1, "a blip of menu bar ended the user's choice");
		s.run(90, false);
		s.run(30, true);
		AUTO_CHECK(s.desktop && s.ons == 2, "not on for the next program");
	}
	{	// Turned off and on again by hand: the user's, never turned off
		AutoSim s;
		s.run(30, true);
		s.desktop = false;
		s.run(1, true);
		s.desktop = true;
		s.run(300, true);
		s.run(300, false);
		AUTO_CHECK(s.desktop && s.offs == 0, "turned off a desktop mode the user turned on again");
	}
	{	// The guest restarts during the program: its menu bar counts as not
		// hidden until it is up again, and desktop mode goes
		AutoSim s;
		s.run(30, true);
		s.run(300, true);
		s.run(90, false);
		AUTO_CHECK(!s.desktop && s.offs == 1, "still on after a restart");
	}
	{	// A game switched away from shows the guest's desktop while in the
		// background, and for a moment after it is switched back to: only
		// the menu bar seen in front counts, so desktop mode stays. If the
		// game has ended, off a second and a half after coming to the front
		AutoSim s;
		s.run(30, true);
		s.run(300, true);
		s.run(300, false, false);
		AUTO_CHECK(s.desktop && s.a.ProgramHasScreen(), "off while in the background");
		s.run(60, false);
		AUTO_CHECK(s.desktop && s.a.ProgramHasScreen(), "off within a second of coming to the front");
		s.run(30, true);
		s.run(300, false, false);
		s.run(60, false);
		AUTO_CHECK(s.desktop && s.offs == 0, "off after a second switch");
		s.run(30, false);
		AUTO_CHECK(!s.desktop && !s.a.ProgramHasScreen() && s.offs == 1, "not off a second and a half after coming to the front");
	}
	{	// "A program has the screen": from half a second of the menu bar
		// hidden to a second and a half of it back, whatever desktop mode
		// does (turned off by hand, or never on), and never while disabled
		AutoSim s;
		s.run(29, true);
		AUTO_CHECK(!s.a.ProgramHasScreen(), "program before half a second");
		s.run(1, true);
		AUTO_CHECK(s.a.ProgramHasScreen(), "no program after half a second");
		s.desktop = false;
		s.run(300, true);
		AUTO_CHECK(s.a.ProgramHasScreen(), "program ended by Ctrl-F2");
		s.run(3, false);
		s.run(10, true);
		s.run(89, false);
		AUTO_CHECK(s.a.ProgramHasScreen(), "program ended before a second and a half");
		s.run(1, false);
		AUTO_CHECK(!s.a.ProgramHasScreen(), "program still on a second and a half on");
		AutoSim t;
		t.a.Enable(false);
		t.run(300, true);
		AUTO_CHECK(!t.a.ProgramHasScreen(), "program while disabled");
	}
	{	// Which host window pieces are held back
		using seamless::HoldPiece;
		AUTO_CHECK(!HoldPiece(0, false, false, false) && !HoldPiece(1, false, false, false), "held with nothing going on");
		AUTO_CHECK(HoldPiece(0, true, false, false) && HoldPiece(0, true, true, false), "main display shown in desktop mode (item 4)");
		AUTO_CHECK(!HoldPiece(0, false, true, false), "main display held after Ctrl-F2 out of desktop mode");
		AUTO_CHECK(HoldPiece(1, false, true, false) && HoldPiece(1, true, true, false), "display 2 shown while a program has the screen (item 8)");
		AUTO_CHECK(!HoldPiece(1, true, false, false), "display 2 held in desktop mode without a program");
		AUTO_CHECK(HoldPiece(1, true, false, true), "display 2 piece made in desktop mode shown into the Space");
	}
	{	// The menu bar rows kept at MBarHeight 0 (items 1 and 7)
		using seamless::MenuBarRows;
		int last = 20;
		AUTO_CHECK(MenuBarRows(0, last) == 20, "no menu bar rows at 0 before any bar");
		AUTO_CHECK(MenuBarRows(22, last) == 22 && last == 22, "bar height not taken");
		AUTO_CHECK(MenuBarRows(0, last) == 22, "a game's hidden bar uncovered the host's menu bar");
		AUTO_CHECK(MenuBarRows(0, last) == 22 && last == 22, "the kept height drifted");
		AUTO_CHECK(MenuBarRows(-1, last) == 20 && MenuBarRows(200, last) == 20, "a wild height not taken as 20");
		AUTO_CHECK(MenuBarRows(20, last) == 20 && last == 20, "the bar back at 20 not taken");
	}
	{	// The empty menu bar through a start and a restart (item 1)
		using seamless::BlankMenuBar;
		AUTO_CHECK(BlankMenuBar(false, false, -1) && BlankMenuBar(false, false, 0), "none while the guest starts");
		AUTO_CHECK(BlankMenuBar(false, true, -1) && BlankMenuBar(false, true, 0), "none after a restart, the old bar still on the screen");
		AUTO_CHECK(BlankMenuBar(false, false, 20), "none with the height set but no bar drawn yet");
		AUTO_CHECK(!BlankMenuBar(false, true, 20), "shown over the guest's own bar");
		AUTO_CHECK(!BlankMenuBar(true, false, 0) && !BlankMenuBar(true, true, 0), "brought back over a game's black screen");
	}
	{	// Waits for the Space to settle, and for two seconds after a switch
		AutoSim s;
		s.run(100, true, false);
		AUTO_CHECK(!s.desktop, "on while not settled");
		s.run(1, true);
		AUTO_CHECK(s.desktop, "not on once settled");
		s.run(60, false);
		s.run(60, false, false);			// Into the Space: not counted
		s.run(59, false);
		AUTO_CHECK(s.desktop, "off within two seconds of going on");
		s.run(1, false);
		AUTO_CHECK(!s.desktop, "not off two seconds after going on");
		s.run(119, true);
		AUTO_CHECK(!s.desktop, "on again within two seconds of going off");
		s.run(1, true);
		AUTO_CHECK(s.desktop && s.ons == 2, "not on again two seconds after going off");
	}
	{	// Turned off in the prefs: never on
		AutoSim s;
		s.a.Enable(false);
		s.run(600, true);
		AUTO_CHECK(!s.desktop && s.ons == 0, "on although turned off");
	}
	{	// MBarHeight is per process, and background processes get a turn of
		// a tick or two every half second or so (seen in a VM): a game in
		// front that lets them run still gets desktop mode, and loses it
		// once its menu bar is back although one of them reads 0
		AutoSim s;
		s.run(600, false);
		for (int i = 0; i < 20; i++) { s.run(28, true); s.run(2, false); }
		AUTO_CHECK(s.desktop && s.ons == 1 && s.offs == 0, "not on for a game that lets background processes run");
		for (int i = 0; i < 2; i++) { s.run(28, false); s.run(2, true); }
		AUTO_CHECK(s.desktop, "off before a second and a half with the menu bar back");
		for (int i = 0; i < 10; i++) { s.run(28, false); s.run(2, true); }
		AUTO_CHECK(!s.desktop && s.ons == 1 && s.offs == 1, "not off with the menu bar back and a background process at 0");
	}
	{	// The menu bar up in front, a background process at 0: never on
		AutoSim s;
		for (int i = 0; i < 40; i++) { s.run(28, false); s.run(2, true); }
		AUTO_CHECK(s.ons == 0, "on for a background process's menu bar");
	}
	{	// Program mode over with the menu bar still hidden (a DrawSprocket
		// game quitting): handed over, it ends once with the menu bar's
		// return, not turned on again in between
		AutoSim s;
		s.desktop = true;				// On for program mode
		s.run(600, true);
		AUTO_CHECK(s.a.Hidden() && !s.a.Owned() && s.ons == 0, "took desktop mode for program mode's");
		s.a.Adopt();
		s.run(17, true);
		s.run(seamless::AutoDesktop::LEAVE_TICKS - 1, false);
		AUTO_CHECK(s.desktop, "off before a second and a half with the menu bar back");
		s.run(1, false);
		AUTO_CHECK(!s.desktop && s.ons == 0 && s.offs == 1, "not off once with the menu bar back");
	}
	{	// A run longer than GLITCH_TICKS counts from its start, and a short
		// one inside it as more of the same
		AutoSim s;
		s.run(600, false);
		s.run(seamless::AutoDesktop::GLITCH_TICKS + 1, true);
		s.run(2, false);
		s.run(seamless::AutoDesktop::ENTER_TICKS - seamless::AutoDesktop::GLITCH_TICKS - 4, true);
		AUTO_CHECK(!s.desktop, "on before half a second");
		s.run(1, true);
		AUTO_CHECK(s.desktop, "not on after half a second, short run inside");
	}
	#undef AUTO_CHECK
	return fails;
}

// Smaller standard sizes for programs, and how a guest screen of one is
// placed on a display-sized window and the pointer mapped into it
static int test_program_modes(void)
{
	int fails = 0;
	#define MODE_CHECK(cond, what) do { if (!(cond)) { printf("FAIL: program modes: %s\n", what); fails++; } } while (0)
	int ws[8], hs[8];
	MODE_CHECK(seamless::StandardModes(3440, 1418, ws, hs, 8) == 6 && ws[5] == 1600 && hs[5] == 1200, "3440x1418: not all six");
	MODE_CHECK(seamless::StandardModes(1470, 926, ws, hs, 8) == 4 && ws[3] == 1152 && hs[3] == 870, "1470x926: not 640x480 to 1152x870");
	MODE_CHECK(seamless::StandardModes(1024, 768, ws, hs, 8) == 2 && ws[1] == 800, "1024x768: the display's own size offered again");
	MODE_CHECK(seamless::StandardModes(1280, 800, ws, hs, 8) == 3, "1280x800: not 640x480, 800x600 and 1024x768");
	MODE_CHECK(seamless::StandardModes(3440, 1418, ws, hs, 2) == 2, "more than asked for");
	MODE_CHECK(seamless::StandardModes(600, 400, ws, hs, 8) == 0, "a size that does not fit");

	// 640x480 on a 3440x1430 window: fills the height, centred
	seamless::FitRect f = seamless::FitScreen(3440, 1430, 1, 640, 480, false);
	MODE_CHECK(f.x == 767 && f.y == 0 && f.w == 1906 && f.h == 1430, "640x480 on 3440x1430 not 1906x1430 at 767,0");
	int gx, gy;
	seamless::FitToGuest(f, 640, 480, 1720, 715, gx, gy);
	MODE_CHECK(gx == 320 && gy == 240, "the middle of the window not the middle of the screen");
	seamless::FitToGuest(f, 640, 480, 0, 0, gx, gy);
	MODE_CHECK(gx == 0 && gy == 0, "the band on the left not clamped to the first column");
	seamless::FitToGuest(f, 640, 480, 3439, 1429, gx, gy);
	MODE_CHECK(gx == 639 && gy == 479, "the band on the right not clamped to the last column");
	seamless::FitToGuest(f, 640, 480, f.x + f.w, f.y + f.h, gx, gy);
	MODE_CHECK(gx == 639 && gy == 479, "the edge of the picture beyond the screen");

	// scale_integer: twice, centred both ways
	f = seamless::FitScreen(3440, 1430, 1, 640, 480, true);
	MODE_CHECK(f.x == 1080 && f.y == 235 && f.w == 1280 && f.h == 960, "integer 640x480 on 3440x1430 not 1280x960 at 1080,235");

	// A Retina display, 2 pixels a point: 1512x945 points, 3024x1890 pixels
	f = seamless::FitScreen(1512, 945, 2, 640, 480, false);
	MODE_CHECK(f.x == 126 && f.y == 0 && f.w == 1260 && f.h == 945, "640x480 at density 2 not 1260x945 points at 126,0");
	f = seamless::FitScreen(1512, 945, 2, 640, 480, true);
	MODE_CHECK(f.w == 960 && f.h == 720 && f.x == 276 && f.y == 112.5f, "integer 640x480 at density 2 not 3x in pixels");

	// A wide guest screen on a tall window: fills the width
	f = seamless::FitScreen(800, 800, 1, 640, 480, false);
	MODE_CHECK(f.x == 0 && f.y == 100 && f.w == 800 && f.h == 600, "640x480 on 800x800 not 800x600 at 0,100");

	// The pointer through the fit, bands on either axis or both: the middle
	// of each guest pixel on the host back to that pixel, and the bands
	// clamped to the nearest edge. In desktop mode's Space below a camera
	// housing (1800x1131 points) too.
	struct Prog { int win_w, win_h; float density; int gw, gh; bool integer; const char *what; };
	const Prog progs[] = {
		{ 1800, 1131, 2, 640, 480, false, "640x480 in the Space below a camera housing" },
		{ 1800, 1131, 2, 640, 480, true, "640x480 in the Space, scale_integer" },
		{ 1800, 1131, 2, 1600, 1200, false, "1600x1200 in the Space" },
		{ 1800, 1131, 2, 1024, 768, true, "1024x768 in the Space, scale_integer" },
		{ 800, 800, 1, 640, 480, false, "640x480 in a tall window" },
		{ 3440, 1430, 1, 640, 480, true, "640x480 on 3440x1430, scale_integer" },
	};
	for (size_t i = 0; i < sizeof(progs) / sizeof(progs[0]); i++) {
		const Prog &p = progs[i];
		f = seamless::FitScreen(p.win_w, p.win_h, p.density, p.gw, p.gh, p.integer);
		int bad = 0;
		for (int y = 0; y < p.gh; y += (y < 3 || y > p.gh - 4) ? 1 : 29)
			for (int x = 0; x < p.gw; x += (x < 3 || x > p.gw - 4) ? 1 : 31) {
				seamless::FitToGuest(f, p.gw, p.gh, f.x + (x + 0.5f) * f.w / p.gw, f.y + (y + 0.5f) * f.h / p.gh, gx, gy);
				bad += gx != x || gy != y;
			}
		MODE_CHECK(bad == 0, p.what);
		if (f.x >= 1) {
			seamless::FitToGuest(f, p.gw, p.gh, f.x / 2, f.y + f.h / 2, gx, gy);
			MODE_CHECK(gx == 0 && gy == p.gh / 2, "the band on the left not on the first column, its row kept");
			seamless::FitToGuest(f, p.gw, p.gh, f.x + f.w + f.x / 2, f.y + f.h / 2, gx, gy);
			MODE_CHECK(gx == p.gw - 1 && gy == p.gh / 2, "the band on the right not on the last column, its row kept");
		}
		if (f.y >= 1) {
			seamless::FitToGuest(f, p.gw, p.gh, f.x + f.w / 2, f.y / 2, gx, gy);
			MODE_CHECK(gx == p.gw / 2 && gy == 0, "the band at the top not on the first row, its column kept");
			seamless::FitToGuest(f, p.gw, p.gh, f.x + f.w / 2, f.y + f.h + f.y / 2, gx, gy);
			MODE_CHECK(gx == p.gw / 2 && gy == p.gh - 1, "the band at the bottom not on the last row, its column kept");
		}
	}
	#undef MODE_CHECK
	return fails;
}

// The guest screen's size in seamless mode and in desktop mode, what it
// follows, and the pointer through any scaling of the guest screen. The
// steps (seamless mode's size, desktop mode's, what the size follows, the
// rows shown above the guest screen, a point of the overlay to the guest)
// are passed in, so that each step done otherwise can be put in and shown
// to fail.
struct DeskSteps {
	const char *name;
	// 'inset': the band beside a camera housing (0 for none), which must
	// not shorten the guest screen in seamless mode
	int (*layout)(int display_h, int host_mbar, int guest_mbar, int inset, int &h);
	int (*space)(int space_w, int space_h, int top, int &w, int &h);
	seamless::Follow (*follows)(int space, bool by_user, bool program);
	int (*band)(int win_h, int gh, int top);
	void (*to_guest)(int win_w, int win_h, float density, int gw, int gh, int rows, bool integer,
		float px, float py, int &gx, int &gy);
};

static int layout_now(int display_h, int host_mbar, int guest_mbar, int, int &h)
{
	return seamless::LayoutRows(display_h, host_mbar, guest_mbar, h);
}

// The steps as they were before desktop mode allowed for a camera housing:
// the same size in seamless mode and desktop mode, all the rows shown
// whatever the window's height, and the overlay taken to show the guest
// screen 1:1 from its top left
static int old_layout(int display_h, int host_mbar, int guest_mbar, int, int &h)
{
	const int top = host_mbar > guest_mbar ? host_mbar - guest_mbar : 0;
	h = display_h - top;
	return top;
}

static int old_space(int, int, int top, int &, int &)
{
	return top;
}

static seamless::Follow old_follows(int space, bool, bool program)
{
	return !program && space == 0 ? seamless::FOLLOW_DISPLAY : seamless::FOLLOW_NONE;
}

static int old_band(int, int, int top)
{
	return top;
}

static void old_to_guest(int, int, float, int gw, int, int rows, bool, float px, float py, int &gx, int &gy)
{
	gx = (int)px;
	gy = (int)floorf(py - rows);
	if (gy < 0 && gy >= -rows && gx >= 0 && gx < gw)
		gy = 0;
}

// Steps done otherwise. The guest screen left short in seamless mode, so
// that the Space below a camera housing shows it 1:1 (the first try: the
// bottom of the display was then out of the guest's reach)
static int short_layout(int display_h, int host_mbar, int guest_mbar, int inset, int &h)
{
	const int top = host_mbar > guest_mbar ? host_mbar - guest_mbar : 0;
	const int below = inset > 0 ? (inset > host_mbar ? inset : host_mbar) : 0;
	h = display_h - (top > below ? top : below);
	return top;
}

// The Space's size taken on every display, with room or without
static int space_always(int space_w, int space_h, int top, int &w, int &h)
{
	if (space_w <= 0 || space_h <= 0)
		return top;
	w = space_w;
	h = space_h;
	return 0;
}

// The display read again in the Space, where the host's menu bar is hidden:
// no rows above the guest screen, which grows into them
static int space_reread(int space_w, int space_h, int top, int &w, int &h)
{
	if (space_w > 0 && space_h > 0) {
		h += top;
		top = 0;
	}
	return seamless::SpaceLayout(space_w, space_h, top, w, h);
}

// The Space followed while a program has set its own resolution, for
// desktop mode turned on for a program, or on the way in and out
static seamless::Follow follows_program(int space, bool by_user, bool)
{
	return seamless::LayoutFollows(space, by_user, false);
}

static seamless::Follow follows_auto(int space, bool, bool program)
{
	return seamless::LayoutFollows(space, true, program);
}

static seamless::Follow follows_moving(int space, bool by_user, bool program)
{
	return seamless::LayoutFollows(space == 2 ? 1 : space, by_user, program);
}

static int test_desktop_scale(const DeskSteps &s, bool quiet)
{
	int fails = 0;
	#define DESK_CHECK(cond, ...) do { if (!(cond)) { if (!quiet) { printf("FAIL: desktop scale: "); printf(__VA_ARGS__); printf("\n"); } fails++; } } while (0)
	const int GMBAR = 20;

	// Seamless mode: the guest screen goes to the display's bottom edge,
	// both menu bars ending on the same row. A 14-inch MacBook Pro at
	// 1800x1169 points: menu bar 39 points, camera housing band 38
	int h = 0, top = s.layout(1169, 39, GMBAR, 38, h);
	DESK_CHECK(top == 19 && h == 1150, "seamless mode, camera housing: %d rows above a guest screen %d tall, not 19 above 1150, to the display's bottom", top, h);
	top = s.layout(1440, 24, GMBAR, 0, h);
	DESK_CHECK(top == 4 && h == 1436, "seamless mode, no camera housing: %d rows above %d, not 4 above 1436", top, h);
	top = s.layout(1169, 0, GMBAR, 38, h);
	DESK_CHECK(top == 0 && h == 1169, "seamless mode, camera housing, menu bar hidden: %d rows above %d, not 0 above 1169", top, h);
	top = s.layout(1080, 0, GMBAR, 0, h);
	DESK_CHECK(top == 0 && h == 1080, "seamless mode, no menu bar: %d rows above %d, not 0 above 1080", top, h);

	// Desktop mode: the guest screen takes the Space's size where it does
	// not fit the Space (below a camera housing), and keeps seamless mode's
	// size, with its rows, where it does. The Space starts from seamless
	// mode's layout as it was read out of the Space (the host's menu bar is
	// hidden in it), and once the guest is at the Space's size it stays.
	struct Size { int display_w, display_h, mbar, inset, space_w, space_h, w, h, top; const char *what; };
	const Size sizes[] = {
		{ 1800, 1169, 39, 38, 1800, 1131, 1800, 1131, 0, "the Space below a camera housing" },
		{ 1800, 1169, 39, 38, 1800, 1130, 1800, 1130, 0, "the Space below the menu bar, camera housing" },
		{ 1800, 1169, 0, 38, 1800, 1131, 1800, 1131, 0, "the Space below a camera housing, menu bar hidden" },
		{ 1800, 1169, 39, 0, 1800, 1169, 1800, 1150, 19, "a display of that size without a camera housing" },
		{ 2560, 1440, 24, 0, 2560, 1440, 2560, 1436, 4, "a display without a camera housing" },
		{ 1800, 1169, 39, 38, 0, 0, 1800, 1150, 19, "the Space's size not known yet" },
	};
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		const Size &p = sizes[i];
		int w = p.display_w;
		top = s.layout(p.display_h, p.mbar, GMBAR, p.inset, h);
		top = s.space(p.space_w, p.space_h, top, w, h);
		DESK_CHECK(w == p.w && h == p.h && top == p.top, "desktop mode, %s: guest screen %dx%d with %d rows above it, not %dx%d with %d",
			p.what, w, h, top, p.w, p.h, p.top);
		if (p.space_w > 0) {
			const int w1 = w, h1 = h, top1 = top;
			top = s.space(p.space_w, p.space_h, top, w, h);
			DESK_CHECK(w == w1 && h == h1 && top == top1, "desktop mode, %s: switched again, to %dx%d with %d rows above it",
				p.what, w, h, top);
		}
	}

	// What the guest screen's size follows: the display out of the Space,
	// the Space once there with desktop mode the user's; nothing while a
	// program has set its own resolution or has the whole screen (desktop
	// mode for it shows the guest scaled), or on the way in or out
	struct Follows { int space; bool by_user, program; seamless::Follow want; const char *what; };
	const Follows follows[] = {
		{ 0, true, false, seamless::FOLLOW_DISPLAY, "seamless mode" },
		{ 0, false, false, seamless::FOLLOW_NONE, "seamless mode, a program has the whole screen" },
		{ 1, true, false, seamless::FOLLOW_SPACE, "desktop mode, the user's" },
		{ 1, false, false, seamless::FOLLOW_NONE, "desktop mode for a program" },
		{ 2, true, false, seamless::FOLLOW_NONE, "on the way into the Space or out of it" },
		{ 2, false, false, seamless::FOLLOW_NONE, "on the way, for a program" },
		{ 0, true, true, seamless::FOLLOW_NONE, "program mode, out of the Space" },
		{ 1, true, true, seamless::FOLLOW_NONE, "program mode in desktop mode, the user's" },
		{ 1, false, true, seamless::FOLLOW_NONE, "program mode in desktop mode for it" },
		{ 2, true, true, seamless::FOLLOW_NONE, "program mode, on the way" },
	};
	for (size_t i = 0; i < sizeof(follows) / sizeof(follows[0]); i++) {
		const Follows &p = follows[i];
		const seamless::Follow f = s.follows(p.space, p.by_user, p.program);
		DESK_CHECK(f == p.want, "%s: follows %d, not %d", p.what, (int)f, (int)p.want);
	}

	// Desktop mode for a program that keeps seamless mode's size, in the
	// Space below a camera housing: the rows above the guest screen go, as
	// many as there is no room for, and the guest screen is shown as large
	// as fits
	struct Band { int win_h, gh, top, rows; const char *what; };
	const Band bands[] = {
		{ 1131, 1150, 19, 0, "the Space below a camera housing, no room" },
		{ 1160, 1150, 19, 10, "room for some of the rows" },
		{ 1169, 1150, 19, 19, "the overlay's own size" },
		{ 1440, 1436, 4, 4, "a display without a camera housing" },
		{ 1131, 1131, 0, 0, "the guest at the Space's size" },
	};
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
		const Band &p = bands[i];
		const int rows = s.band(p.win_h, p.gh, p.top);
		DESK_CHECK(rows == p.rows, "%s: %d rows above a guest screen %d tall in a window %d tall, not %d",
			p.what, rows, p.gh, p.win_h, p.rows);
	}

	// Desktop mode shows the guest screen 1:1: the full-screen Space is the
	// display below the camera housing (or, for all we know, below the menu
	// bar), or the whole display without one. Also the overlay at its own
	// size, in seamless mode.
	struct Space { int display_h, mbar, inset, win_h; bool integer; const char *what; };
	const Space spaces[] = {
		{ 1169, 39, 38, 1131, false, "below the camera housing" },
		{ 1169, 39, 38, 1130, false, "below the menu bar, camera housing" },
		{ 1169, 39, 38, 1131, true, "below the camera housing, scale_integer" },
		{ 1169, 0, 38, 1131, false, "below the camera housing, menu bar hidden" },
		{ 1169, 39, 0, 1169, false, "a display of that size without a camera housing" },
		{ 1440, 24, 0, 1440, false, "a display without a camera housing" },
		{ 1169, 39, 38, 0, false, "seamless mode, camera housing" },
		{ 1440, 24, 0, 0, false, "seamless mode, no camera housing" },
	};
	for (size_t i = 0; i < sizeof(spaces) / sizeof(spaces[0]); i++) {
		const Space &p = spaces[i];
		int w = 1800;
		top = s.layout(p.display_h, p.mbar, GMBAR, p.inset, h);
		if (p.win_h)
			top = s.space(1800, p.win_h, top, w, h);
		const int win_h = p.win_h ? p.win_h : h + top;	// (0: the overlay's own size)
		const int rows = s.band(win_h, h, top);
		const seamless::FitRect f = seamless::FitScreen(1800, win_h, 2, w, h + rows, p.integer);
		DESK_CHECK(w == 1800 && f.x == 0 && f.y == 0 && f.w == 1800 && f.h == win_h,
			"%s: guest screen %dx%d with %d rows above it shown at %.2f,%.2f %.2fx%.2f in a window 1800x%d, not 1:1",
			p.what, w, h, rows, f.x, f.y, f.w, f.h, win_h);
		// ... and the pointer at 1:1 as it always was
		const float xs[] = { -3.5f, -0.5f, 0, 0.25f, 17.75f, 899.5f, 1799.9f, 1800, 1850 };
		const float ys[] = { -30, -1, 0, 3.5f, 18.99f, 19, 19.5f, 600, 1129.9f, 1131, 1200 };
		for (size_t a = 0; a < sizeof(xs) / sizeof(xs[0]); a++)
			for (size_t b = 0; b < sizeof(ys) / sizeof(ys[0]); b++) {
				int gx, gy, wx, wy;
				s.to_guest(1800, win_h, 2, w, h, rows, p.integer, xs[a], ys[b], gx, gy);
				old_to_guest(1800, win_h, 2, w, h, rows, p.integer, xs[a], ys[b], wx, wy);
				DESK_CHECK(gx == wx && gy == wy, "%s: %.2f,%.2f to %d,%d, not %d,%d as at 1:1", p.what, xs[a], ys[b], gx, gy, wx, wy);
			}
	}

	// Where scaling stays, the pointer goes through it, bands and all: the
	// middle of each guest pixel on the host back to that pixel
	struct Scaled { int win_w, win_h; float density; int gw, gh, top; bool integer; const char *what; };
	const Scaled scaled[] = {
		{ 1800, 1131, 2, 1800, 1150, 19, false, "the guest screen of before in the Space below a camera housing" },
		{ 1800, 1131, 2, 1800, 1150, 19, true, "the same, scale_integer" },
		{ 1800, 1100, 2, 1800, 1130, 19, false, "a Space shorter than the guest screen" },
		{ 3600, 2338, 2, 1800, 1150, 19, false, "mag_rate 2" },
		{ 1800, 1131, 2, 640, 480, 0, false, "640x480 in the Space" },
		{ 3440, 1430, 1, 1024, 768, 0, true, "1024x768, scale_integer" },
	};
	for (size_t i = 0; i < sizeof(scaled) / sizeof(scaled[0]); i++) {
		const Scaled &p = scaled[i];
		const int rows = s.band(p.win_h, p.gh, p.top);
		const seamless::FitRect f = seamless::FitScreen(p.win_w, p.win_h, p.density, p.gw, p.gh + rows, p.integer);
		int bad = 0, bx = 0, by = 0, rx = 0, ry = 0;
		for (int gy = 0; gy < p.gh; gy += (gy < 3 || gy > p.gh - 4) ? 1 : 37)
			for (int gx = 0; gx < p.gw; gx += (gx < 3 || gx > p.gw - 4) ? 1 : 41) {
				const float hx = f.x + (gx + 0.5f) * f.w / p.gw, hy = f.y + (gy + rows + 0.5f) * f.h / (p.gh + rows);
				int x, y;
				s.to_guest(p.win_w, p.win_h, p.density, p.gw, p.gh, rows, p.integer, hx, hy, x, y);
				if ((x != gx || y != gy) && !bad++) {
					bx = gx; by = gy; rx = x; ry = y;
				}
			}
		DESK_CHECK(bad == 0, "%s: %d guest pixels missed, the first %d,%d taken for %d,%d", p.what, bad, bx, by, rx, ry);
	}

	// As reported: the Space below the camera housing, 1800x1131, showing
	// the guest screen of before (1800x1150, 19 rows above it) at 0.97,
	// with bands 29.5 points wide either side. The pointer at the picture's
	// left edge is on the first column, at its right edge on the last.
	int gx, gy;
	s.to_guest(1800, 1131, 2, 1800, 1150, 19, false, 29.75f, 600, gx, gy);
	DESK_CHECK(gx == 0, "the picture's left edge on column %d, not 0", gx);
	s.to_guest(1800, 1131, 2, 1800, 1150, 19, false, 1770.25f, 600, gx, gy);
	DESK_CHECK(gx == 1799, "the picture's right edge on column %d, not 1799", gx);
	s.to_guest(1800, 1131, 2, 1800, 1150, 19, false, 900, 1130.9f, gx, gy);
	DESK_CHECK(gy == 1149, "the picture's bottom on row %d, not 1149", gy);
	s.to_guest(1800, 1131, 2, 1800, 1150, 19, false, 900, 0.5f, gx, gy);
	DESK_CHECK(gy == 0, "the rows above the guest screen on row %d, not on the menu bar (0)", gy);

	// Not clamped: off the guest screen stays off it (other displays, and
	// whether the pointer is on the guest at all, are decided from these)
	s.to_guest(1800, 1131, 2, 1800, 1150, 0, false, 5, 500, gx, gy);
	DESK_CHECK(gx < 0, "the band on the left taken for column %d", gx);
	s.to_guest(1800, 1131, 2, 1800, 1150, 0, false, 1795, 500, gx, gy);
	DESK_CHECK(gx >= 1800, "the band on the right taken for column %d", gx);
	s.to_guest(1800, 1169, 2, 1800, 1150, 19, false, 1900, 5, gx, gy);
	DESK_CHECK(gx == 1900 && gy == -14, "off to the right, in the rows above: %d,%d, not 1900,-14", gx, gy);
	#undef DESK_CHECK
	return fails;
}

// Each step as it was, alone and all together, must fail the checks above
static int test_desktop_scale_mutants(void)
{
	using namespace seamless;
	const DeskSteps mutants[] = {
		{ "everything as it was", old_layout, old_space, old_follows, old_band, old_to_guest },
		{ "desktop mode at seamless mode's size", layout_now, old_space, LayoutFollows, BandRows, OverlayToGuest },
		{ "the Space never followed", layout_now, SpaceLayout, old_follows, BandRows, OverlayToGuest },
		{ "the seamless guest screen left short below a camera housing", short_layout, SpaceLayout, LayoutFollows, BandRows, OverlayToGuest },
		{ "the Space's size on every display", layout_now, space_always, LayoutFollows, BandRows, OverlayToGuest },
		{ "the display read again in the Space", layout_now, space_reread, LayoutFollows, BandRows, OverlayToGuest },
		{ "followed in program mode", layout_now, SpaceLayout, follows_program, BandRows, OverlayToGuest },
		{ "followed while a program has the whole screen", layout_now, SpaceLayout, follows_auto, BandRows, OverlayToGuest },
		{ "the Space followed on the way in and out", layout_now, SpaceLayout, follows_moving, BandRows, OverlayToGuest },
		{ "all the rows above it always", layout_now, SpaceLayout, LayoutFollows, old_band, OverlayToGuest },
		{ "the pointer taken at 1:1", layout_now, SpaceLayout, LayoutFollows, BandRows, old_to_guest },
	};
	int fails = 0;
	for (size_t i = 0; i < sizeof(mutants) / sizeof(mutants[0]); i++) {
		const int n = test_desktop_scale(mutants[i], true);
		if (n == 0) {
			printf("FAIL: desktop scale: the mutant \"%s\" passes\n", mutants[i].name);
			fails++;
		} else
			printf("desktop scale: the mutant \"%s\" fails %d checks, as it should\n", mutants[i].name, n);
	}
	return fails;
}

static unsigned rnd(unsigned &seed) { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7fff; }
static uint32 rnd32(unsigned &seed) { const uint32 a = rnd(seed); return a | (rnd(seed) << 15); }

// The drag mask worked out rectangle by rectangle, as the frame changes,
// must equal the mask worked out over the whole frame each time; and the
// rectangles reported must cover every mask pixel that changed.
static int test_mask_rect(void)
{
	const int w = 97, h = 61, pitch = w * 4 + 8;
	int fails = 0;
	unsigned seed = 12345;
	for (int round = 0; round < 4; round++) {
		const bool per_win = round & 1, with_was = round & 2;
		std::vector<uint8> base(w * h), fb(pitch * h), full(w * h), fprev(w * h), part(w * h), pprev(w * h), shown(w * h);
		std::vector<uint32> ref(w * h);
		std::vector<uint16> own(w * h), was(w * h);
		for (int i = 0; i < w * h; i++) {
			base[i] = rnd(seed) % 5 == 0 ? 0xff : 0;
			own[i] = rnd(seed) % 7 == 0;
			was[i] = rnd(seed) % 9 == 0;
			ref[i] = rnd32(seed);
		}
		for (int y = 0; y < h; y++)
			memcpy(&fb[y * pitch], &ref[y * w], w * 4);
		const uint16 *wp = with_was ? &was[0] : NULL;
		seamless::MaskRect(w, 0, 0, w, h, &base[0], &full[0], &fprev[0], &fb[0], pitch, &ref[0], &own[0], wp, per_win);
		part = full; pprev = fprev; shown = full;
		for (int step = 0; step < 300; step++) {
			// Change a small box of the frame: new pixels, or back to the reference
			int bx = rnd(seed) % w, by = rnd(seed) % h, bw = 1 + rnd(seed) % 12, bh = 1 + rnd(seed) % 9;
			if (bx + bw > w) bw = w - bx;
			if (by + bh > h) bh = h - by;
			const bool back = rnd(seed) % 3 == 0;
			for (int y = by; y < by + bh; y++)
				for (int x = bx; x < bx + bw; x++) {
					uint32 v = back ? ref[y * w + x] : rnd32(seed);
					memcpy(&fb[y * pitch + x * 4], &v, 4);
				}
			seamless::MaskRect(w, 0, 0, w, h, &base[0], &full[0], &fprev[0], &fb[0], pitch, &ref[0], &own[0], wp, per_win);
			seamless::Rect d = seamless::MaskRect(w, bx, by, bx + bw, by + bh, &base[0], &part[0], &pprev[0], &fb[0], pitch, &ref[0], &own[0], wp, per_win);
			if (part != full || pprev != fprev) {
				printf("FAILED: mask by rectangle differs from the whole at round %d step %d\n", round, step);
				fails++;
				break;
			}
			// What a viewer would hold after redrawing only the reported box
			for (int y = d.y; y < d.y + d.h; y++)
				memcpy(&shown[y * w + d.x], &part[y * w + d.x], d.w);
			if (shown != full) {
				printf("FAILED: reported box %d,%d %dx%d misses a change at round %d step %d\n", d.x, d.y, d.w, d.h, round, step);
				fails++;
				break;
			}
		}
	}
	return fails;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--pure")) {
		const DeskSteps now = { "now", layout_now, seamless::SpaceLayout, seamless::LayoutFollows,
			seamless::BandRows, seamless::OverlayToGuest };
		int f = test_raises() + test_auto_desktop() + test_program_modes() + test_mask_rect()
			+ test_desktop_scale(now, false) + test_desktop_scale_mutants();
		printf(f ? "FAILED\n" : "ok\n");
		return f ? 1 : 0;
	}
	std::vector<uint8> whole((size_t)W * H, 0), parts((size_t)W * H, 0);
	std::string line;
	int n = 0, fails = 0;
	while (std::getline(std::cin, line)) {
		if (line.empty())
			continue;
		std::vector<uint8> r = unhex(line);
		if (!seamless::RasteriseRegion(&r[0], r.size(), W, H, mark, n == 0 ? &whole[0] : &parts[0])) {
			printf("FAIL: region %d malformed\n", n);
			fails++;
		}
		n++;
	}
	size_t area = 0, diff = 0;
	for (size_t i = 0; i < whole.size(); i++) {
		area += whole[i];
		diff += whole[i] != parts[i];
	}
	printf("%d regions, layer area %zu pixels, %zu pixels differ\n", n, area, diff);
	if (n < 2 || area == 0 || diff != 0)
		fails++;

	// Malformed data must be rejected, not crash
	const uint8 bad1[] = {0, 14, 0, 0, 0, 10, 0, 10, 0, 1, 0, 2};			// Row never ends
	const uint8 bad2[] = {0, 18, 0, 0, 0, 10, 0, 10, 0, 1, 0, 2, 0x7f, 0xff, 0x7f, 0xff};	// Size beyond data
	if (seamless::RasteriseRegion(bad1, sizeof(bad1), W, H, mark, &parts[0])) { printf("FAIL: bad1 accepted\n"); fails++; }
	if (seamless::RasteriseRegion(bad2, sizeof(bad2), W, H, mark, &parts[0])) { printf("FAIL: bad2 accepted\n"); fails++; }
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
