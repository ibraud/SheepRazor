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
	{	// The program ends while the emulator is in the background: off
		// when it is in front again, not before
		AutoSim s;
		s.run(30, true);
		s.run(300, true);
		s.run(300, false, false);
		AUTO_CHECK(s.desktop, "off while in the background");
		s.run(1, false);
		AUTO_CHECK(!s.desktop, "not off once in front again");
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
		int f = test_raises() + test_auto_desktop() + test_mask_rect();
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
