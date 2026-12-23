/*
 *  testctl_commands.cpp - Scripted test control channel: the commands
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  One command per line, one reply line per command ("ok ..." or "err ...").
 *  Each command is a function below; the table at the end of the file names
 *  them. testctl.cpp has the channel itself.
 *
 *    size                 -> ok WIDTH HEIGHT DEPTHBITS
 *    mouse X Y            move the pointer (guest screen coordinates)
 *    down [BUTTON]        press a mouse button (default 0)
 *    up [BUTTON]          release a mouse button
 *    rclick               a host right-click: press and release the right button as the host
 *                         sends it (Control-click with the prefs item "rightclick")
 *    click X Y            move, press and release button 0
 *    dclick X Y           double click
 *    drag X1 Y1 X2 Y2     press at 1, move to 2 in steps, release
 *    keydown CODE         Mac virtual key code, decimal or 0x hex
 *    keyup CODE
 *    key CODE             press and release
 *    gamma                -> ok base ... opengl ... screen ... shown ... (five points each: OpenGL's base and ramp,
 *                            the video driver's ramp in red, green and blue, and what the host shows the screen through)
 *    gamma test R G B     scale the screen's ramp to these percentages (100 100 100: as the guest set it)
 *    shot PATH            write the guest screen to a 24-bit BMP file, through the gamma ramp where the host shows
 *                         it through one (Thousands and Millions, prefs item "gamma"); "shot raw PATH": never
 *    desktop on|off       -> ok (seamless mode: show or hide the guest desktop)
 *    seamless             -> ok win X Y guest X Y opaque 0|1 desktop 0|1 button 0|1 menu 0|1 space N auto N (host pointer as seamless
 *                            mode sees it; space: 1 the guest screen is in a full-screen Space or on its way, 2 the test
 *                            switch below; auto: 1 desktop mode is on for a full-screen program, +2 that is enabled)
 *    autodesktop on|off   -> ok (desktop mode for full-screen programs, as the prefs item autodesktop)
 *    seamless pixels      -> ok N windows W drawn D unread U (per-window seamless mode: of the W host windows, N
 *                            pixels kept that differ from the frame where the guest shows the window, 0 once
 *                            the guest has stopped drawing, -1 if no frame came; D pixels their textures draw
 *                            that differ from those kept, 0 at any time; U windows not read back at their own
 *                            size, on a display with more than one pixel to a point)
 *    seamless displays    -> ok origin X Y display X Y W H HX HY ... (the displays host windows are cut to, main first:
 *                            canvas origin in guest coordinates, each one's place on the canvas and its host position)
 *    seamless colours     -> ok N | WxH PIXELS mean R G B max R G B | ... (what each host window shows)
 *    seamless windows     -> ok N | ADDR DISPLAY X Y W H shown|held|new | ... (the host windows kept, front to back:
 *                            the guest window's record, the display of the piece (1 the main one), its place on
 *                            the host and size, and whether the host shows it, it is held back (desktop mode, a
 *                            program with the whole screen, the switch "space" below) or not drawn yet;
 *                            tools/guestwin/hostcheck.py compares the list with the guest's windows)
 *    debug noraise|nooverlay|space|dragcheck|active on|off   seamless mode fault-finding switches (dragcheck: see
 *                            AGENTS.md; space: the host windows
 *                            act as in desktop mode, without the Space; SEAMLESS_DEBUG=space,nooverlay in the
 *                            environment sets them from start-up, before any host window is made; active,
 *                            Windows: behave as the foreground application without taking focus from the
 *                            person at the host)
 *    grab [letgo|hotkey]  -> ok grabbed 0|1 letgo 0|1 (the mouse grab; letgo lets go as the hotkey does;
 *                            hotkey presses the hotkey, Ctrl-F5)
 *    cursor               -> ok guest 0|1 host 0|1 displays D1 D2 ... hot X Y (the guest shows its cursor on
 *                            some display; SDL shows the host cursor; each display's state; the hot spot)
 *    peek ADDR LEN        -> ok HEXBYTES (guest memory, at most 1024 bytes)
 *    poke ADDR HEXBYTES   -> ok (write guest low memory or RAM, at most 16 bytes; e.g. poke 0xbaa 0000 sets
 *                            the menu bar's height to 0 as a full-screen game does. Low-memory globals such
 *                            as this one are kept per process: the write goes to whichever process is current
 *                            at the time, not always the one in front)
 *    fps X Y W MS         -> ok CHANGES MS (watch W pixels of screen row Y from X for MS
 *                         milliseconds and count how often they change: frames drawn there)
 *    pad attach|detach    a virtual game controller, for InputSprocket tests ("gamepad" pref)
 *    pad axis N VALUE     set its axis N (SDL's order) to -32768..32767
 *    pad button N 0|1     release or press its button N (SDL's order)
 *    quit                 close this connection
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "adb.h"
#include "video.h"
#include "testctl.h"
#include "testctl_host.h"
#include "opengl.h"
#include "gamepad.h"
#include "seamless.h"
#include "seamless_host.h"
#include "testctl_parse.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
static void sleep_ms(int ms) { Sleep(ms); }

// Half a millisecond without using the processor. Delay_usec() spins for
// anything this short on Windows, which would put a whole core's worth of
// time into the very process the 'fps' command is used to measure.
static void sleep_half_ms(void)
{
	static HANDLE timer = NULL;
	static bool tried = false;
	if (!tried) {
		tried = true;
		timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
	}
	LARGE_INTEGER due;
	due.QuadPart = -5000;				// In units of 100 ns, relative
	if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE))
		WaitForSingleObject(timer, 10);
	else
		Sleep(1);
}
#else
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
static void sleep_half_ms(void) { usleep(500); }
#endif

using testctl::Line;


/*
 *  What a build without seamless mode or SDL3 video lacks
 *
 *  Some commands call into the SDL3 video driver (video_sdl3.cpp) and the
 *  seamless host code (seamless_host.cpp). Both are built only with SDL3,
 *  and seamless mode only where ENABLE_SEAMLESS is set (macOS). Elsewhere
 *  these stand in for them, so that the test channel still links. Each
 *  condition is the opposite of the one round the real definition.
 */

#if !(defined(USE_SDL_VIDEO) && defined(USE_SDL3))
void VideoRightButton(bool down) { if (down) ADBMouseDown(1); else ADBMouseUp(1); }
int VideoMouseGrabState(void) { return 0; }
void VideoMouseLetGo(void) {}
void VideoMouseHotkey(void) {}
int VideoHostCursorShown(void) { return -1; }
bool video_gamma_test(int r, int g, int b) { return false; }
const uint8 *video_gamma_ramp(void) { return NULL; }
#endif
#if !(defined(USE_SDL_VIDEO) && defined(USE_SDL3) && defined(ENABLE_SEAMLESS))
void SeamlessFakeLayout(bool on, int x, int y, int w, int h, int top) {}
void seamless_set_fake_extra(int index, int on, int x, int y, int w, int h, int top) {}
int seamless_canvas_shot(int index, const char *path) { return -1; }
#endif
#if !(defined(ENABLE_SEAMLESS) && defined(USE_SDL3))
int seamless::HostOverlayShot(int d, const char *path) { return -1; }
int seamless::HostPixelCheck(int out[3]) { return -1; }
const char *seamless::HostPixelReport(char *buf, int size) { snprintf(buf, size, "ok 0"); return buf; }
const char *seamless::HostWindowReport(char *buf, int size) { snprintf(buf, size, "ok 0"); return buf; }
#endif


/*
 *  What several commands need
 */

// A reply made as printf makes it
static std::string reply(const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return buf;
}

// The bits a pixel takes at a depth mode (APPLE_1_BIT to APPLE_32_BIT), 0 for any other
static int mode_bits(uint32 apple_mode)
{
	switch (apple_mode) {
	case APPLE_1_BIT: return 1;
	case APPLE_2_BIT: return 2;
	case APPLE_4_BIT: return 4;
	case APPLE_8_BIT: return 8;
	case APPLE_16_BIT: return 16;
	case APPLE_32_BIT: return 32;
	}
	return 0;
}

// Is guest memory from addr mapped for len bytes: low memory, RAM and, if
// asked, ROM? Anything else would fault.
static bool guest_mapped(unsigned long addr, unsigned long len, bool rom_too)
{
	const unsigned long end = addr + len;
	const bool in_low = end <= 0x3000;
	const bool in_ram = addr >= RAMBase && end <= (unsigned long)RAMBase + RAMSize;
	const bool in_rom = rom_too && addr >= ROMBase && end <= (unsigned long)ROMBase + ROM_AREA_SIZE;
	return in_low || in_ram || in_rom;
}


/*
 *  Screen capture
 */

// Convert the guest frame buffer to bottom-up 24-bit BGR rows (BMP order)
static bool capture_screen(std::vector<uint8> &out, int &w, int &h, bool raw)
{
	if (screen_base == 0)		// video_activated is not maintained by the SDL driver
		return false;
	const VideoInfo &m = VModes[cur_mode];
	w = m.viXsize;
	h = m.viYsize;
	const uint32 row_bytes = m.viRowBytes;
	const uint8 *fb = Mac2HostAddr(screen_base);
	const int row_out = testctl::BmpRowBytes(w);
	out.assign((size_t)row_out * h, 0);
	const int bits = mode_bits(m.viAppleMode);
	if (!bits)
		return false;

	// As the host shows it: 256 colours and below have the ramp in their colours
	const uint8 *ramp = raw || bits <= 8 ? NULL : video_gamma_ramp();
	for (int y = 0; y < h; y++) {
		const uint8 *src = fb + (size_t)y * row_bytes;
		uint8 *dst = &out[(size_t)(h - 1 - y) * row_out];
		for (int x = 0; x < w; x++) {
			uint8 r, g, b;
			testctl::FrameRGB(src, x, bits, mac_pal, r, g, b);
			if (ramp) {
				r = ramp[r]; g = ramp[256 + g]; b = ramp[512 + b];
			}
			dst[x * 3] = b; dst[x * 3 + 1] = g; dst[x * 3 + 2] = r;
		}
	}
	return true;
}

static bool write_bmp(const char *path, bool raw)
{
	std::vector<uint8> px;
	int w, h;
	if (!capture_screen(px, w, h, raw))
		return false;
	uint8 hdr[54];
	testctl::BmpHeader(hdr, w, h, (uint32)px.size());
	FILE *f = fopen(path, "wb");
	if (!f)
		return false;
	bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr)
	       && fwrite(&px[0], 1, px.size(), f) == px.size();
	fclose(f);
	return ok;
}

static std::string cmd_shot(const Line &l)
{
	char path[1024] = "";
	const bool raw = !strncmp(l.args, "raw ", 4);
	if (sscanf(raw ? l.args + 4 : l.args, " %1023[^\r\n]", path) != 1) return "err usage: shot [raw] PATH";
	return write_bmp(path, raw) ? "ok" : "err capture failed";
}

static std::string cmd_size(const Line &)
{
	if (screen_base == 0)
		return "err no video";
	const VideoInfo &m = VModes[cur_mode];
	return reply("ok %d %d %d", m.viXsize, m.viYsize, mode_bits(m.viAppleMode));
}


/*
 *  Pointer and keys
 */

static volatile uint64 last_pointer_command = 0;

bool TestCtlHoldsPointer(void)
{
	const uint64 t = last_pointer_command;
	return t != 0 && GetTicks_usec() - t < 3000000;
}

static void click_at(int x, int y)
{
	ADBMouseMoved(x, y);
	sleep_ms(60);
	ADBMouseDown(0);
	sleep_ms(90);
	ADBMouseUp(0);
	sleep_ms(60);
}

static std::string cmd_mouse(const Line &l)
{
	int x, y;
	if (sscanf(l.args, "%d %d", &x, &y) != 2) return "err usage: mouse X Y";
	ADBMouseMoved(x, y);
	return "ok";
}

// Relative mouse movement, as with the host mouse grabbed: the ADB
// mouse's handler gets the movement, as programs using InputSprocket
// need. "rel off" goes back to absolute positions.
static std::string cmd_rel(const Line &l)
{
	int dx, dy;
	if (!strncmp(l.args, "off", 3)) {
		ADBSetRelMouseMode(false);
		return "ok";
	}
	if (sscanf(l.args, "%d %d", &dx, &dy) != 2) return "err usage: rel DX DY | rel off";
	last_pointer_command = GetTicks_usec();
	ADBSetRelMouseMode(true);
	ADBMouseMoved(dx, dy);
	return "ok";
}

static std::string button(const Line &l, bool down)
{
	int b = 0;
	sscanf(l.args, "%d", &b);
	if (b < 0 || b > 2) return "err button";
	if (down) ADBMouseDown(b); else ADBMouseUp(b);
	return "ok";
}
static std::string cmd_down(const Line &l) { return button(l, true); }
static std::string cmd_up(const Line &l) { return button(l, false); }

static std::string cmd_rclick(const Line &)
{
	VideoRightButton(true);
	sleep_ms(150);
	VideoRightButton(false);
	sleep_ms(200);				// The Control-click's steps go out a tick apart
	return "ok";
}

static std::string clicks(const Line &l, int times)
{
	int x, y;
	if (sscanf(l.args, "%d %d", &x, &y) != 2) return "err usage: click X Y";
	for (int i = 0; i < times; i++)
		click_at(x, y);
	return "ok";
}
static std::string cmd_click(const Line &l) { return clicks(l, 1); }
static std::string cmd_dclick(const Line &l) { return clicks(l, 2); }

static std::string cmd_drag(const Line &l)
{
	int a, b, c, d;
	if (sscanf(l.args, "%d %d %d %d", &a, &b, &c, &d) != 4) return "err usage: drag X1 Y1 X2 Y2";
	ADBMouseMoved(a, b);
	sleep_ms(80);
	ADBMouseDown(0);
	sleep_ms(120);
	const int steps = 20;
	for (int i = 1; i <= steps; i++) {
		ADBMouseMoved(a + (c - a) * i / steps, b + (d - b) * i / steps);
		sleep_ms(25);
	}
	sleep_ms(120);
	ADBMouseUp(0);
	return "ok";
}

// key CODE presses and releases; keydown and keyup do the one or the other
static std::string keys(const Line &l, bool down, bool up)
{
	char *end;
	long code = strtol(l.args, &end, 0);
	if (end == l.args || code < 0 || code > 127) return "err usage: key CODE (0..127)";
	if (down) ADBKeyDown((int)code);
	if (down && up) sleep_ms(60);
	if (up) ADBKeyUp((int)code);
	return "ok";
}
static std::string cmd_key(const Line &l) { return keys(l, true, true); }
static std::string cmd_keydown(const Line &l) { return keys(l, true, false); }
static std::string cmd_keyup(const Line &l) { return keys(l, false, true); }

// grab [letgo|hotkey]: the mouse grab as it is; letgo lets go as the
// hotkey does, so that a script never leaves the pointer held; hotkey
// presses it, and the reply comes after the next refreshes
static std::string cmd_grab(const Line &l)
{
	if (!strncmp(l.args, "letgo", 5))
		VideoMouseLetGo();
	else if (!strncmp(l.args, "hotkey", 6)) {
		VideoMouseHotkey();
		sleep_ms(100);
	}
	const int g = VideoMouseGrabState();
	return reply("ok grabbed %d letgo %d", g & 1, (g >> 1) & 1);
}

// The cursor: whether the guest shows it (on any display), whether SDL
// shows the host cursor, each display's own state (1 shown, 0 hidden),
// and the hot spot of the picture the host cursor has
static std::string cmd_cursor(const Line &)
{
	std::string r = reply("ok guest %d host %d displays", VideoCursorShown() ? 1 : 0, VideoHostCursorShown());
	for (int i = 0; i < 4; i++) {
		const int s = VideoCursorShownOn(i);
		if (s >= 0)
			r += reply(" %d", s);
	}
	return r + reply(" hot %d %d", MacCursor[2], MacCursor[3]);
}

// The ADB mouse: the ADB block, the handler the mouse's data goes to, its
// handler ID (which Talk 0 layout it gets), and whether a program has
// replaced the system's handler (which grabs the host mouse)
static std::string cmd_adb(const Line &)
{
	uint32 base = ReadMacInt32(0xcf8);
	if (!base || base == 0xffffffff)
		return "err no ADB yet";
	uint32 system = 0;
	const bool replaced = ADBMouseHandlerReplaced(&system);
	return reply("ok base %08x handler %08x data %08x id %d system %08x%s", base,
		ReadMacInt32(base + 16), ReadMacInt32(base + 20), ADBMouseHandlerID(), system,
		replaced ? " replaced" : "");
}

static std::string cmd_pad(const Line &l)
{
	return GamepadTestCommand(l.args);
}


/*
 *  Gamma ramps
 */

// Five points of a ramp, as " A B C D E"
template <class Ramp, class Get>
static std::string five(const Ramp &ramp, Get get)
{
	std::string r;
	static const int at[5] = { 0, 64, 128, 192, 255 };
	for (int i = 0; i < 5; i++)
		r += reply(" %d", get(ramp, at[i]));
	return r;
}
static int ramp_byte(const uint8 *const &ramp, int i) { return ramp[i]; }
static int gamma_red(rgb_color *const &g, int i) { return g[i].red; }
static int gamma_green(rgb_color *const &g, int i) { return g[i].green; }
static int gamma_blue(rgb_color *const &g, int i) { return g[i].blue; }

// The gamma ramps for OpenGL: the Mac's own, and what OpenGL's pixels go
// through ("off" when nothing); five points of the red channel each. Then
// the video driver's ramp, red then green then blue, and what the host
// puts the screen's pixels through (red), "off" when nothing.
// "gamma test R G B": the screen's ramp scaled to these percentages
// (100 100 100: as the guest set it), without a guest program.
static std::string cmd_gamma(const Line &l)
{
	int tr, tg, tb;
	if (sscanf(l.args, "test %d %d %d", &tr, &tg, &tb) == 3)
		return video_gamma_test(tr, tg, tb) ? "ok" : "err not on this host";
	const uint8 *base = GLGammaBase(), *ramp = GLGammaRamp(), *shown = video_gamma_ramp();
	rgb_color *screen = mac_gamma;
	std::string r = "ok base" + five(base, ramp_byte);
	r += " opengl" + (ramp ? five(ramp, ramp_byte) : std::string(" off"));
	r += " screen" + five(screen, gamma_red) + five(screen, gamma_green) + five(screen, gamma_blue);
	r += " shown" + (shown ? five(shown, ramp_byte) : std::string(" off"));
	return r;
}


/*
 *  Displays
 */

// Seamless mode: pretend the display is at X,Y with size WxH and a menu
// bar that leaves TOP rows above the guest screen
static std::string cmd_layout(const Line &l)
{
	int x = 0, y = 0, w = 0, h = 0, top = 0;
	if (!strncmp(l.args, "off", 3)) {
		SeamlessFakeLayout(false, 0, 0, 0, 0, 0);
		return "ok";
	}
	if (sscanf(l.args, "%d %d %d %d %d", &x, &y, &w, &h, &top) != 5 || w < 320 || h - top < 240 || top < 0)
		return "err usage: layout X Y W H TOP | layout off";
	SeamlessFakeLayout(true, x, y, w, h, top);
	return "ok";
}

// dm move|disable|enable|main|depth|remove|new REFNUM [X Y]: a Display
// Manager call in the guest (depth: X is the depth mode, 128 to 133, and Y
// the resolution ID)
static std::string cmd_dm(const Line &l)
{
	static const char *const usage = "err usage: dm move|disable|enable|main|depth|remove|new REFNUM [X Y]";
	static const char *const ops[] = { "move", "disable", "enable", "main", "depth", "remove", "new", NULL };	// Ops 1 to 7
	char what[16] = "";
	int ref = 0, x = 0, y = 0;
	if (sscanf(l.args, "%15s %d %d %d", what, &ref, &x, &y) < 2)
		return usage;
	const int op = testctl::Index(ops, what) + 1;
	if (!op) return usage;
	seamless::RequestDisplayCall(op, ref, x, y);
	for (int i = 0; i < 300 && seamless::DisplayCallResult() == 1; i++)
		sleep_ms(20);
	if (seamless::DisplayCallResult() == 1)
		return "err not carried out";
	return reply("ok result %d", seamless::DisplayCallResult());
}

// Displays after the first, numbered from 2:
// xd list | xd N on|off | xd N size W H | xd N shot FILE | xd N overlay FILE
// xd N canvas FILE | xd N host X Y W H [TOP] | xd N nohost | xd N realhost
struct ExtraDisplay {
	int index;					// 1 for display 2
	uint32 base;				// Its frame buffer
	int w, h, depth, refnum;
	const char *args;			// The command's arguments, from N
};

static std::string xd_list(void)
{
	int row_bytes = 0, w = 0, h = 0, depth = 0, refnum = 0;
	std::string r = reply("ok %d", VideoExtraCount());
	for (int i = 2; i <= 4; i++)
		if (VideoExtraBase(i - 1, w, h, depth, refnum)) {
			VideoExtraColours(i - 1, row_bytes, NULL);
			r += reply(" [%d: refnum %d, %dx%d, depth mode %d, row bytes %d]", i, refnum, w, h, depth, row_bytes);
		}
	return r.substr(0, 255);	// (the reply was always cut to 255 characters)
}

static std::string xd_on(const ExtraDisplay &d) { VideoExtraActive(d.index, true); return "ok"; }
static std::string xd_off(const ExtraDisplay &d) { VideoExtraActive(d.index, false); return "ok"; }

static std::string xd_size(const ExtraDisplay &d)
{
	int nw = 0, nh = 0;
	if (sscanf(d.args, "%*d %*s %d %d", &nw, &nh) != 2 || nw < 320 || nh < 240)
		return "err usage: xd N size W H";
	VideoExtraSize(d.index, nw, nh);
	return "ok";
}

// Stand-in for its host display (position, size, menu bar rows), no host
// display at all, or back to the real one
static std::string xd_host(const ExtraDisplay &d)
{
	int x = 0, y = 0, hw = 0, hh = 0, top = 0;
	if (sscanf(d.args, "%*d %*s %d %d %d %d %d", &x, &y, &hw, &hh, &top) < 4)
		return "err usage: xd N host X Y W H [TOP] | xd N nohost | xd N realhost";
	seamless_set_fake_extra(d.index, 1, x, y, hw, hh, top);
	return "ok";
}
static std::string xd_nohost(const ExtraDisplay &d) { seamless_set_fake_extra(d.index, 2, 0, 0, 0, 0, 0); return "ok"; }
static std::string xd_realhost(const ExtraDisplay &d) { seamless_set_fake_extra(d.index, 0, 0, 0, 0, 0, 0); return "ok"; }

static std::string xd_overlay(const ExtraDisplay &d)
{
	char path[1024] = "";
	if (sscanf(d.args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N overlay FILE";
	return reply("ok %d", seamless::HostOverlayShot(d.index, path));
}

// Its frame buffer as a PPM file, at any depth: converted here, apart
// from the host side's conversion, to check that
static std::string xd_shot(const ExtraDisplay &d)
{
	char path[1024] = "";
	if (sscanf(d.args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N shot FILE";
	if (d.depth < APPLE_1_BIT || d.depth > APPLE_32_BIT) return "err unknown depth";
	static rgb_color pal[256];
	int row_bytes = 0;
	VideoExtraColours(d.index, row_bytes, pal);
	const int bits = 1 << (d.depth - APPLE_1_BIT);
	FILE *f = fopen(path, "wb");
	if (!f) return "err cannot write";
	fprintf(f, "P6\n%d %d\n255\n", d.w, d.h);
	const uint8 *p = Mac2HostAddr(d.base);
	for (int y = 0; y < d.h; y++)
		for (int x = 0; x < d.w; x++) {
			uint8 rgb[3];
			testctl::FrameRGB(p + (size_t)y * row_bytes, x, bits, pal, rgb[0], rgb[1], rgb[2]);
			fwrite(rgb, 1, 3, f);
		}
	fclose(f);
	return "ok";
}

// What the host is given for it (seamless mode, more than one display),
// as a PPM file
static std::string xd_canvas(const ExtraDisplay &d)
{
	char path[1024] = "";
	if (sscanf(d.args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N canvas FILE";
	return reply("ok %d", seamless_canvas_shot(d.index, path));
}

static std::string cmd_xd(const Line &l)
{
	static const char *const usage = "err usage: xd list | xd N on|off | xd N size W H | xd N shot FILE";
	static const struct { const char *name; std::string (*run)(const ExtraDisplay &); } subs[] = {
		{ "on", xd_on }, { "off", xd_off }, { "size", xd_size },
		{ "host", xd_host }, { "nohost", xd_nohost }, { "realhost", xd_realhost },
		{ "overlay", xd_overlay }, { "shot", xd_shot }, { "canvas", xd_canvas },
	};
	if (!strncmp(l.args, "list", 4))
		return xd_list();
	int n = 0;
	char what[16] = "";
	if (sscanf(l.args, "%d %15s", &n, what) != 2 || n < 2 || n > 4)
		return usage;
	ExtraDisplay d = { n - 1, 0, 0, 0, 0, 0, l.args };
	d.base = VideoExtraBase(d.index, d.w, d.h, d.depth, d.refnum);
	if (!d.base) return "err no such display";
	for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++)
		if (!strcmp(what, subs[i].name))
			return subs[i].run(d);
	return usage;
}

static std::string cmd_vsize(const Line &l)
{
	int w = 0, h = 0;
	if (sscanf(l.whole, "%*s %d %d", &w, &h) != 2 || w < 320 || h < 240)
		return "err usage: vsize W H";
	VideoDisplaySize(w, h);
	return "ok";
}

static std::string cmd_dci(const Line &)
{
	VideoConnectChanged();
	return "ok";
}


/*
 *  Seamless mode
 */

static std::string cmd_desktop(const Line &l)
{
	seamless::SetShowDesktop(!strcmp(l.args, "on"));
	return "ok";
}

// The displays the host windows are cut to, main first: canvas origin in
// guest global coordinates, then for each its rectangle on the canvas and
// the host position of its top left corner. With none set, the guest
// screen alone, where the overlay window is.
static std::string seamless_displays(void)
{
	seamless::Display d[8];
	int ox = 0, oy = 0;
	int n = seamless::DisplaysCopy(d, 8, ox, oy);
	if (n == 0) {
		const seamless::TickInfo t = seamless::GetTickInfo();
		const seamless::Display one = { 0, 0, (int)VModes[cur_mode].viXsize, (int)VModes[cur_mode].viYsize, t.win_x, t.win_y };
		d[0] = one;
		n = 1;
	}
	std::string r = reply("ok origin %d %d", ox, oy);
	for (int i = 0; i < n && r.size() < 512; i++)
		r += reply(" display %d %d %d %d %d %d", d[i].x, d[i].y, d[i].w, d[i].h, d[i].host_x, d[i].host_y);
	return r.substr(0, 511);
}

static std::string seamless_pixels(void)
{
	int out[3] = { 0, 0, 0 };
	const int n = seamless::HostPixelCheck(out);
	return reply("ok %d windows %d drawn %d unread %d", n, out[0], out[1], out[2]);
}

static std::string seamless_colours(void)
{
	char buf[2048];
	return seamless::HostPixelReport(buf, sizeof(buf));
}

static std::string seamless_windows(void)
{
	char buf[4096];
	return seamless::HostWindowReport(buf, sizeof(buf));
}

static std::string seamless_state(void)
{
	const seamless::TickInfo t = seamless::GetTickInfo();
	return reply("ok win %d %d guest %d %d opaque %d desktop %d button %d menu %d space %d auto %d", t.win_x, t.win_y, t.guest_x, t.guest_y,
		(int)t.opaque, (int)seamless::ShowDesktop(), (int)seamless::GuestButtonDown(), (int)seamless::MenuOpen(),
		(int)seamless::space_mode | (seamless::debug_space ? 2 : 0),
		(int)seamless::auto_desktop.Owned() | (seamless::auto_desktop.Enabled() ? 2 : 0));
}

static std::string cmd_seamless(const Line &l)
{
	if (!strcmp(l.args, "displays")) return seamless_displays();
	if (!strcmp(l.args, "pixels")) return seamless_pixels();
	if (!strcmp(l.args, "colours")) return seamless_colours();
	if (!strcmp(l.args, "windows")) return seamless_windows();
	return seamless_state();
}

static std::string cmd_autodesktop(const Line &l)
{
	seamless::auto_desktop.Enable(!strcmp(l.args, "on"));
	return "ok";
}

static std::string cmd_debug(const Line &l)
{
	static const char *const usage = "err usage: debug noraise|nooverlay|space|dragcheck|active on|off";
	static const char *const names[] = { "noraise", "nooverlay", "space", "dragcheck", "active", NULL };
	static bool *const switches[] = { &seamless::debug_no_raise, &seamless::debug_no_overlay, &seamless::debug_space,
		&seamless::debug_drag_check, &seamless::debug_active };
	char what[32] = "", val[8] = "";
	if (sscanf(l.args, "%31s %7s", what, val) != 2)
		return usage;
	const int i = testctl::Index(names, what);
	if (i < 0)
		return usage;
	*switches[i] = !strcmp(val, "on");
	return "ok";
}


/*
 *  Guest memory and registers
 */

// The row is read straight from the frame buffer, twice a millisecond. One
// row is written quickly enough that a frame counts once; two frames that
// look the same there count as one.
static std::string cmd_fps(const Line &l)
{
	long x = 0, y = 0, w = 0, ms = 0;
	const VideoInfo &vi = VModes[cur_mode];
	const int bpp = vi.viAppleMode == APPLE_32_BIT ? 4 : (vi.viAppleMode == APPLE_16_BIT ? 2 : 1);
	if (sscanf(l.args, "%li %li %li %li", &x, &y, &w, &ms) != 4 || x < 0 || y < 0 || w < 1 || w > 2048
		|| x + w > vi.viXsize || y >= vi.viYsize || ms < 1 || ms > 60000)
		return "err usage: fps X Y W MS";
	const uint8 *row = Mac2HostAddr((uint32)(screen_base + y * vi.viRowBytes + x * bpp));
	std::string last((const char *)row, w * bpp);
	long changes = 0;
	const uint64 start = GetTicks_usec();
	while (GetTicks_usec() - start < (uint64)ms * 1000) {
		if (memcmp(row, last.data(), w * bpp) != 0) {
			last.assign((const char *)row, w * bpp);
			changes++;
		}
		sleep_half_ms();
	}
	return reply("ok %ld %ld", changes, ms);
}

static std::string cmd_peek(const Line &l)
{
	unsigned long addr = 0, len = 0;
	if (sscanf(l.args, "%li %li", (long *)&addr, (long *)&len) != 2 || len == 0 || len > 1024)
		return "err usage: peek ADDR LEN (LEN 1..1024)";
	if (!guest_mapped(addr, len, true))
		return "err address not mapped";
	std::string r = "ok ";
	char hex[4];
	for (unsigned long i = 0; i < len; i++) {
		snprintf(hex, sizeof(hex), "%02x", ReadMacInt8((uint32)(addr + i)));
		r += hex;
	}
	return r;
}

static std::string cmd_poke(const Line &l)
{
	unsigned long addr = 0;
	char hex[40] = "";
	if (sscanf(l.args, "%li %39s", (long *)&addr, hex) != 2 || strlen(hex) % 2 || strlen(hex) > 32)
		return "err usage: poke ADDR HEXBYTES (1..16 bytes)";
	const unsigned long len = strlen(hex) / 2;
	if (!guest_mapped(addr, len, false))
		return "err address not low memory or RAM";
	uint8 bytes[16];
	if (!testctl::HexBytes(hex, bytes, len))
		return "err bad hex";
	for (unsigned long i = 0; i < len; i++)
		WriteMacInt8((uint32)(addr + i), bytes[i]);
	return "ok";
}

// May a stack frame at sp be read?
static bool frame_readable(uint32 sp)
{
	return !(sp & 3) && sp >= RAMBase && sp + 12 <= RAMBase + RAMSize;
}

// regs: pc, lr, ctr, r1, r2, then the return addresses saved along the
// stack's back chain (PowerOpen: back chain at 0, saved LR at 8)
static std::string cmd_regs(const Line &)
{
	uint32 r[5];
	GetGuestRegisters(r);
	std::string out = reply("ok pc=%08x lr=%08x ctr=%08x r1=%08x r2=%08x chain", r[0], r[1], r[2], r[3], r[4]);
	uint32 sp = r[3];
	for (int i = 0; i < 12 && frame_readable(sp); i++) {
		const uint32 next = ReadMacInt32(sp);
		if (next <= sp)
			break;
		sp = next;
		if (!frame_readable(sp))
			break;
		out += reply(" %08x", ReadMacInt32(sp + 8));
	}
	return out;
}


/*
 *  The commands, by name ("quit" is the channel's own)
 */

static const testctl::Command commands[] = {
	{ "size", cmd_size, false },
	{ "rel", cmd_rel, false },			// (it takes the pointer itself, when it moves it)
	{ "grab", cmd_grab, false },
	{ "cursor", cmd_cursor, false },
	{ "adb", cmd_adb, false },
	{ "pad", cmd_pad, false },
	{ "gamma", cmd_gamma, false },
	{ "mouse", cmd_mouse, true },
	{ "down", cmd_down, true },
	{ "up", cmd_up, true },
	{ "rclick", cmd_rclick, true },
	{ "click", cmd_click, true },
	{ "dclick", cmd_dclick, true },
	{ "drag", cmd_drag, true },
	{ "key", cmd_key, false },
	{ "keydown", cmd_keydown, false },
	{ "keyup", cmd_keyup, false },
	{ "layout", cmd_layout, false },
	{ "dm", cmd_dm, false },
	{ "xd", cmd_xd, false },
	{ "vsize", cmd_vsize, false },
	{ "dci", cmd_dci, false },
	{ "desktop", cmd_desktop, false },
	{ "seamless", cmd_seamless, false },
	{ "autodesktop", cmd_autodesktop, false },
	{ "debug", cmd_debug, false },
	{ "fps", cmd_fps, false },
	{ "peek", cmd_peek, false },
	{ "poke", cmd_poke, false },
	{ "regs", cmd_regs, false },
	{ "shot", cmd_shot, false },
};

std::string TestCtlCommand(const std::string &text)
{
	Line line;
	if (!testctl::Split(text, line))
		return "err empty";
	const testctl::Command *c = testctl::Find(commands, sizeof(commands) / sizeof(commands[0]), line.cmd);
	if (!c)
		return "err unknown command";
	// Pointer commands take priority over the host pointer for a while
	if (c->pointer)
		last_pointer_command = GetTicks_usec();
	return c->run(line);
}
