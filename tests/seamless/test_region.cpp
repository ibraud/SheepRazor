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
	#undef MODE_CHECK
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
		int f = test_raises() + test_auto_desktop() + test_program_modes() + test_mask_rect();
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
