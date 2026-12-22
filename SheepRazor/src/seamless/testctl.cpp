/*
 *  testctl.cpp - Scripted test control channel
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  A line-based protocol on a loopback TCP port, for driving the guest from
 *  test scripts on hosts where nobody is at the screen. One command per
 *  line, one reply line per command ("ok ..." or "err ...").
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
#include "prefs.h"
#include "video.h"
#include "testctl.h"
#include "opengl.h"
#include "gamepad.h"
#include "seamless.h"
#include "seamless_host.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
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
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <pthread.h>
typedef int sock_t;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
static void sleep_ms(int ms) { usleep(ms * 1000); }
static void sleep_half_ms(void) { usleep(500); }
#endif

static sock_t listen_sock = INVALID_SOCKET;
static volatile bool running = false;


/*
 *  What a build without seamless mode or SDL3 video lacks
 *
 *  Some commands call into the SDL3 video driver (video_sdl3.cpp) and the
 *  seamless host code (seamless_host.cpp). Both are built only with SDL3,
 *  and seamless mode only where ENABLE_SEAMLESS is set (macOS). Elsewhere
 *  these stand in for them, so that the test channel still links. Each
 *  condition is the opposite of the one round the real definition.
 */

// A host right button press or release (video_sdl3.cpp; elsewhere the button as is)
void VideoRightButton(bool down);
#if !(defined(USE_SDL_VIDEO) && defined(USE_SDL3))
void VideoRightButton(bool down) { if (down) ADBMouseDown(1); else ADBMouseUp(1); }
int VideoMouseGrabState(void) { return 0; }
void VideoMouseLetGo(void) {}
void VideoMouseHotkey(void) {}
int VideoHostCursorShown(void) { return -1; }
#endif
#if !(defined(USE_SDL_VIDEO) && defined(USE_SDL3))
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
#endif


/*
 *  Screen capture
 */

// Pixel x of a frame buffer row at 'bits' bits, with colours 'pal' at 1 to 8
static void frame_rgb(const uint8 *src, int x, int bits, const rgb_color *pal, uint8 &r, uint8 &g, uint8 &b)
{
	if (bits == 32) {				// xRGB, big endian
		r = src[x * 4 + 1]; g = src[x * 4 + 2]; b = src[x * 4 + 3];
	} else if (bits == 16) {		// xRRRRRGG GGGBBBBB, big endian; 5 bits widened as SDL does
		const uint16 v = (src[x * 2] << 8) | src[x * 2 + 1];
		r = (v >> 10) & 0x1f; g = (v >> 5) & 0x1f; b = v & 0x1f;
		r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
	} else {						// Indexed, most significant bits first
		const int per_byte = 8 / bits;
		const int shift = (per_byte - 1 - (x % per_byte)) * bits;
		const uint8 idx = (src[x / per_byte] >> shift) & ((1 << bits) - 1);
		r = pal[idx].red; g = pal[idx].green; b = pal[idx].blue;
	}
}

// Convert the guest frame buffer to bottom-up 24-bit BGR rows (BMP order)
static bool capture_screen(std::vector<uint8> &out, int &w, int &h, int &bits, bool raw = true)
{
	if (screen_base == 0)		// video_activated is not maintained by the SDL driver
		return false;
	const VideoInfo &m = VModes[cur_mode];
	w = m.viXsize;
	h = m.viYsize;
	const uint32 row_bytes = m.viRowBytes;
	const uint8 *fb = Mac2HostAddr(screen_base);
	const int row_out = (w * 3 + 3) & ~3;
	out.assign((size_t)row_out * h, 0);

	switch (m.viAppleMode) {
	case APPLE_1_BIT: bits = 1; break;
	case APPLE_2_BIT: bits = 2; break;
	case APPLE_4_BIT: bits = 4; break;
	case APPLE_8_BIT: bits = 8; break;
	case APPLE_16_BIT: bits = 16; break;
	case APPLE_32_BIT: bits = 32; break;
	default: return false;
	}

	// As the host shows it: 256 colours and below have the ramp in their colours
	extern const uint8 *video_gamma_ramp(void);
	const uint8 *ramp = raw || bits <= 8 ? NULL : video_gamma_ramp();
	for (int y = 0; y < h; y++) {
		const uint8 *src = fb + (size_t)y * row_bytes;
		uint8 *dst = &out[(size_t)(h - 1 - y) * row_out];
		for (int x = 0; x < w; x++) {
			uint8 r, g, b;
			frame_rgb(src, x, bits, mac_pal, r, g, b);
			if (ramp) {
				r = ramp[r]; g = ramp[256 + g]; b = ramp[512 + b];
			}
			dst[x * 3] = b; dst[x * 3 + 1] = g; dst[x * 3 + 2] = r;
		}
	}
	return true;
}

static void put32(uint8 *p, uint32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static bool write_bmp(const char *path, bool raw)
{
	std::vector<uint8> px;
	int w, h, bits;
	if (!capture_screen(px, w, h, bits, raw))
		return false;
	uint8 hdr[54];
	memset(hdr, 0, sizeof(hdr));
	hdr[0] = 'B'; hdr[1] = 'M';
	put32(hdr + 2, 54 + (uint32)px.size());
	put32(hdr + 10, 54);
	put32(hdr + 14, 40);
	put32(hdr + 18, w);
	put32(hdr + 22, h);
	hdr[26] = 1;
	hdr[28] = 24;
	put32(hdr + 34, (uint32)px.size());
	FILE *f = fopen(path, "wb");
	if (!f)
		return false;
	bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr)
	       && fwrite(&px[0], 1, px.size(), f) == px.size();
	fclose(f);
	return ok;
}


/*
 *  Command handling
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

static std::string handle(const std::string &line)
{
	char cmd[32] = "";
	int a = 0, b = 0, c = 0, d = 0;
	char path[1024] = "";
	if (sscanf(line.c_str(), "%31s", cmd) != 1)
		return "err empty";
	const char *args = line.c_str() + strlen(cmd);
	while (*args == ' ') args++;

	// Pointer commands take priority over the host pointer for a while
	if (!strcmp(cmd, "mouse") || !strcmp(cmd, "down") || !strcmp(cmd, "up") || !strcmp(cmd, "click")
	 || !strcmp(cmd, "dclick") || !strcmp(cmd, "drag") || !strcmp(cmd, "rclick"))
		last_pointer_command = GetTicks_usec();

	if (!strcmp(cmd, "size")) {
		if (screen_base == 0)
			return "err no video";
		const VideoInfo &m = VModes[cur_mode];
		int bits = 0;
		switch (m.viAppleMode) {
		case APPLE_1_BIT: bits = 1; break;
		case APPLE_2_BIT: bits = 2; break;
		case APPLE_4_BIT: bits = 4; break;
		case APPLE_8_BIT: bits = 8; break;
		case APPLE_16_BIT: bits = 16; break;
		case APPLE_32_BIT: bits = 32; break;
		}
		char r[64];
		snprintf(r, sizeof(r), "ok %d %d %d", m.viXsize, m.viYsize, bits);
		return r;
	}
	// Relative mouse movement, as with the host mouse grabbed: the ADB
	// mouse's handler gets the movement, as programs using InputSprocket
	// need. "rel off" goes back to absolute positions.
	if (!strcmp(cmd, "rel")) {
		if (!strncmp(args, "off", 3)) {
			ADBSetRelMouseMode(false);
			return "ok";
		}
		if (sscanf(args, "%d %d", &a, &b) != 2) return "err usage: rel DX DY | rel off";
		last_pointer_command = GetTicks_usec();
		ADBSetRelMouseMode(true);
		ADBMouseMoved(a, b);
		return "ok";
	}
	// The ADB mouse: the ADB block, the handler the mouse's data goes to, its
	// handler ID (which Talk 0 layout it gets), and whether a program has
	// replaced the system's handler (which grabs the host mouse)
	if (!strcmp(cmd, "grab")) {
		// grab [letgo|hotkey]: the mouse grab as it is; letgo lets go as the
		// hotkey does, so that a script never leaves the pointer held;
		// hotkey presses it, and the reply comes after the next refreshes
		extern int VideoMouseGrabState(void);
		extern void VideoMouseLetGo(void);
		extern void VideoMouseHotkey(void);
		if (!strncmp(args, "letgo", 5))
			VideoMouseLetGo();
		else if (!strncmp(args, "hotkey", 6)) {
			VideoMouseHotkey();
			sleep_ms(100);
		}
		static char r[64];
		const int g = VideoMouseGrabState();
		snprintf(r, sizeof(r), "ok grabbed %d letgo %d", g & 1, (g >> 1) & 1);
		return r;
	}
	// The cursor: whether the guest shows it (on any display), whether SDL
	// shows the host cursor, each display's own state (1 shown, 0 hidden),
	// and the hot spot of the picture the host cursor has
	if (!strcmp(cmd, "cursor")) {
		extern int VideoHostCursorShown(void);
		static char r[128];
		char *p = r;
		p += snprintf(p, sizeof(r), "ok guest %d host %d displays", VideoCursorShown() ? 1 : 0, VideoHostCursorShown());
		for (int i = 0; i < 4; i++) {
			const int s = VideoCursorShownOn(i);
			if (s >= 0)
				p += snprintf(p, r + sizeof(r) - p, " %d", s);
		}
		snprintf(p, r + sizeof(r) - p, " hot %d %d", MacCursor[2], MacCursor[3]);
		return r;
	}
	if (!strcmp(cmd, "adb")) {
		uint32 base = ReadMacInt32(0xcf8);
		static char r[128];
		if (!base || base == 0xffffffff)
			return "err no ADB yet";
		uint32 system = 0;
		const bool replaced = ADBMouseHandlerReplaced(&system);
		snprintf(r, sizeof(r), "ok base %08x handler %08x data %08x id %d system %08x%s", base,
			ReadMacInt32(base + 16), ReadMacInt32(base + 20), ADBMouseHandlerID(), system,
			replaced ? " replaced" : "");
		return r;
	}
	// The gamma ramps for OpenGL: the Mac's own, and what OpenGL's pixels go
	// through ("off" when nothing); five points of the red channel each
	if (!strcmp(cmd, "pad"))
		return GamepadTestCommand(args);
	if (!strcmp(cmd, "gamma")) {
		// "gamma test R G B": the screen's ramp scaled to these percentages
		// (100 100 100: as the guest set it), without a guest program
		int tr, tg, tb;
		if (sscanf(args, "test %d %d %d", &tr, &tg, &tb) == 3) {
			extern bool video_gamma_test(int r, int g, int b);
			return video_gamma_test(tr, tg, tb) ? "ok" : "err not on this host";
		}
		const uint8 *base = GLGammaBase(), *ramp = GLGammaRamp();
		static char r[320];
		char *p = r;
		p += snprintf(p, sizeof(r), "ok base");
		for (int i : {0, 64, 128, 192, 255})
			p += snprintf(p, r + sizeof(r) - p, " %d", base[i]);
		p += snprintf(p, r + sizeof(r) - p, " opengl");
		if (!ramp)
			p += snprintf(p, r + sizeof(r) - p, " off");
		else
			for (int i : {0, 64, 128, 192, 255})
				p += snprintf(p, r + sizeof(r) - p, " %d", ramp[i]);
		// The video driver's ramp, red then green then blue, and whether the
		// host shows the screen through it
		p += snprintf(p, r + sizeof(r) - p, " screen");
		for (int i : {0, 64, 128, 192, 255})
			p += snprintf(p, r + sizeof(r) - p, " %d", mac_gamma[i].red);
		for (int i : {0, 64, 128, 192, 255})
			p += snprintf(p, r + sizeof(r) - p, " %d", mac_gamma[i].green);
		for (int i : {0, 64, 128, 192, 255})
			p += snprintf(p, r + sizeof(r) - p, " %d", mac_gamma[i].blue);
		// What the host puts the screen's pixels through (red), "off" when nothing
		extern const uint8 *video_gamma_ramp(void);
		const uint8 *shown = video_gamma_ramp();
		p += snprintf(p, r + sizeof(r) - p, " shown");
		if (!shown)
			p += snprintf(p, r + sizeof(r) - p, " off");
		else
			for (int i : {0, 64, 128, 192, 255})
				p += snprintf(p, r + sizeof(r) - p, " %d", shown[i]);
		return r;
	}
	if (!strcmp(cmd, "mouse")) {
		if (sscanf(args, "%d %d", &a, &b) != 2) return "err usage: mouse X Y";
		ADBMouseMoved(a, b);
		return "ok";
	}
	if (!strcmp(cmd, "down") || !strcmp(cmd, "up")) {
		sscanf(args, "%d", &a);
		if (a < 0 || a > 2) return "err button";
		if (cmd[0] == 'd') ADBMouseDown(a); else ADBMouseUp(a);
		return "ok";
	}
	if (!strcmp(cmd, "rclick")) {
		VideoRightButton(true);
		sleep_ms(150);
		VideoRightButton(false);
		sleep_ms(200);				// The Control-click's steps go out a tick apart
		return "ok";
	}
	if (!strcmp(cmd, "click") || !strcmp(cmd, "dclick")) {
		if (sscanf(args, "%d %d", &a, &b) != 2) return "err usage: click X Y";
		click_at(a, b);
		if (cmd[0] == 'd') click_at(a, b);
		return "ok";
	}
	if (!strcmp(cmd, "drag")) {
		if (sscanf(args, "%d %d %d %d", &a, &b, &c, &d) != 4) return "err usage: drag X1 Y1 X2 Y2";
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
	if (!strcmp(cmd, "key") || !strcmp(cmd, "keydown") || !strcmp(cmd, "keyup")) {
		char *end;
		long code = strtol(args, &end, 0);
		if (end == args || code < 0 || code > 127) return "err usage: key CODE (0..127)";
		if (strcmp(cmd, "keyup")) ADBKeyDown((int)code);
		if (!strcmp(cmd, "key")) sleep_ms(60);
		if (strcmp(cmd, "keydown")) ADBKeyUp((int)code);
		return "ok";
	}
	if (!strcmp(cmd, "layout")) {
		// Seamless mode: pretend the display is at X,Y with size WxH and
		// a menu bar that leaves TOP rows above the guest screen
		extern void SeamlessFakeLayout(bool on, int x, int y, int w, int h, int top);
		int x = 0, y = 0, w = 0, h = 0, top = 0;
		if (!strncmp(args, "off", 3)) {
			SeamlessFakeLayout(false, 0, 0, 0, 0, 0);
			return "ok";
		}
		if (sscanf(args, "%d %d %d %d %d", &x, &y, &w, &h, &top) != 5 || w < 320 || h - top < 240 || top < 0)
			return "err usage: layout X Y W H TOP | layout off";
		SeamlessFakeLayout(true, x, y, w, h, top);
		return "ok";
	}
	if (!strcmp(cmd, "dm")) {
		// dm move|disable|enable|main|depth|remove|new REFNUM [X Y]: a Display Manager call in the
		// guest (depth: X is the depth mode, 128 to 133, and Y the resolution ID)
		char what[16] = "";
		int ref = 0, x = 0, y = 0;
		if (sscanf(args, "%15s %d %d %d", what, &ref, &x, &y) < 2)
			return "err usage: dm move|disable|enable|main|depth|remove|new REFNUM [X Y]";
		const int op = !strcmp(what, "move") ? 1 : !strcmp(what, "disable") ? 2 : !strcmp(what, "enable") ? 3 : !strcmp(what, "main") ? 4 : !strcmp(what, "depth") ? 5 : !strcmp(what, "remove") ? 6 : !strcmp(what, "new") ? 7 : 0;
		if (!op) return "err usage: dm move|disable|enable|main|depth|remove|new REFNUM [X Y]";
		seamless::RequestDisplayCall(op, ref, x, y);
		for (int i = 0; i < 300 && seamless::DisplayCallResult() == 1; i++)
			sleep_ms(20);
		char buf[64];
		snprintf(buf, sizeof(buf), seamless::DisplayCallResult() == 1 ? "err not carried out" : "ok result %d", seamless::DisplayCallResult());
		return buf;
	}
	if (!strcmp(cmd, "xd")) {
		// Displays after the first, numbered from 2:
		// xd list | xd N on|off | xd N size W H | xd N shot FILE | xd N overlay FILE
		// xd N canvas FILE | xd N host X Y W H [TOP] | xd N nohost | xd N realhost
		extern int VideoExtraCount(void);
		extern void VideoExtraActive(int index, bool active);
		extern void VideoExtraSize(int index, int w, int h);
		extern uint32 VideoExtraBase(int index, int &w, int &h, int &depth_mode, int &refnum);
		extern uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal);
		extern int seamless_canvas_shot(int index, const char *path);
		static char buf[256];
		int row_bytes = 0;
		int n = 0, w = 0, h = 0, depth = 0, refnum = 0;
		char what[16] = "", path[1024] = "";
		if (!strncmp(args, "list", 4)) {
			int len = snprintf(buf, sizeof(buf), "ok %d", VideoExtraCount());
			for (int i = 2; i <= 4; i++)
				if (VideoExtraBase(i - 1, w, h, depth, refnum)) {
					VideoExtraColours(i - 1, row_bytes, NULL);
					len += snprintf(buf + len, sizeof(buf) - len, " [%d: refnum %d, %dx%d, depth mode %d, row bytes %d]", i, refnum, w, h, depth, row_bytes);
				}
			return buf;
		}
		if (sscanf(args, "%d %15s", &n, what) != 2 || n < 2 || n > 4)
			return "err usage: xd list | xd N on|off | xd N size W H | xd N shot FILE";
		const uint32 base = VideoExtraBase(n - 1, w, h, depth, refnum);
		if (!base) return "err no such display";
		if (!strcmp(what, "on") || !strcmp(what, "off")) {
			VideoExtraActive(n - 1, what[1] == 'n');
			return "ok";
		}
		if (!strcmp(what, "size")) {
			int nw = 0, nh = 0;
			if (sscanf(args, "%*d %*s %d %d", &nw, &nh) != 2 || nw < 320 || nh < 240)
				return "err usage: xd N size W H";
			VideoExtraSize(n - 1, nw, nh);
			return "ok";
		}
		if (!strcmp(what, "host") || !strcmp(what, "nohost") || !strcmp(what, "realhost")) {
			// Stand-in for its host display (position, size, menu bar rows),
			// no host display at all, or back to the real one
			extern void seamless_set_fake_extra(int index, int on, int x, int y, int w, int h, int top);
			int x = 0, y = 0, hw = 0, hh = 0, top = 0;
			if (what[0] == 'h' && sscanf(args, "%*d %*s %d %d %d %d %d", &x, &y, &hw, &hh, &top) < 4)
				return "err usage: xd N host X Y W H [TOP] | xd N nohost | xd N realhost";
			seamless_set_fake_extra(n - 1, what[0] == 'h' ? 1 : what[0] == 'n' ? 2 : 0, x, y, hw, hh, top);
			return "ok";
		}
		if (!strcmp(what, "overlay")) {
			if (sscanf(args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N overlay FILE";
			snprintf(buf, sizeof(buf), "ok %d", seamless::HostOverlayShot(n - 1, path));
			return buf;
		}
		if (!strcmp(what, "shot")) {
			// Its frame buffer as a PPM file, at any depth: converted here,
			// apart from the host side's conversion, to check that
			if (sscanf(args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N shot FILE";
			if (depth < APPLE_1_BIT || depth > APPLE_32_BIT) return "err unknown depth";
			static rgb_color pal[256];
			VideoExtraColours(n - 1, row_bytes, pal);
			const int bits = 1 << (depth - APPLE_1_BIT);
			FILE *f = fopen(path, "wb");
			if (!f) return "err cannot write";
			fprintf(f, "P6\n%d %d\n255\n", w, h);
			const uint8 *p = Mac2HostAddr(base);
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++) {
					uint8 rgb[3];
					frame_rgb(p + (size_t)y * row_bytes, x, bits, pal, rgb[0], rgb[1], rgb[2]);
					fwrite(rgb, 1, 3, f);
				}
			fclose(f);
			return "ok";
		}
		if (!strcmp(what, "canvas")) {
			// What the host is given for it (seamless mode, more than one
			// display), as a PPM file
			if (sscanf(args, "%*d %*s %1023[^\r\n]", path) != 1) return "err usage: xd N canvas FILE";
			snprintf(buf, sizeof(buf), "ok %d", seamless_canvas_shot(n - 1, path));
			return buf;
		}
		return "err usage: xd list | xd N on|off | xd N size W H | xd N shot FILE";
	}
	if (!strcmp(cmd, "vsize")) {
		extern void VideoDisplaySize(int w, int h);
		int w = 0, h = 0;
		if (sscanf(line.c_str(), "%*s %d %d", &w, &h) != 2 || w < 320 || h < 240)
			return "err usage: vsize W H";
		VideoDisplaySize(w, h);
		return "ok";
	}
	if (!strcmp(cmd, "dci")) {
		extern void VideoConnectChanged(void);
		VideoConnectChanged();
		return "ok";
	}
	if (!strcmp(cmd, "desktop")) {
		seamless::SetShowDesktop(!strcmp(args, "on"));
		return "ok";
	}
	if (!strcmp(cmd, "seamless") && !strcmp(args, "displays")) {
		// The displays the host windows are cut to, main first: canvas
		// origin in guest global coordinates, then for each its rectangle on
		// the canvas and the host position of its top left corner. With
		// none set, the guest screen alone, where the overlay window is.
		seamless::Display d[8];
		int ox = 0, oy = 0;
		int n = seamless::DisplaysCopy(d, 8, ox, oy);
		if (n == 0) {
			const seamless::TickInfo t = seamless::GetTickInfo();
			const seamless::Display one = { 0, 0, (int)VModes[cur_mode].viXsize, (int)VModes[cur_mode].viYsize, t.win_x, t.win_y };
			d[0] = one;
			n = 1;
		}
		static char buf[512];
		int len = snprintf(buf, sizeof(buf), "ok origin %d %d", ox, oy);
		for (int i = 0; i < n && len < (int)sizeof(buf); i++)
			len += snprintf(buf + len, sizeof(buf) - len, " display %d %d %d %d %d %d", d[i].x, d[i].y, d[i].w, d[i].h, d[i].host_x, d[i].host_y);
		return buf;
	}
	if (!strcmp(cmd, "seamless") && !strcmp(args, "pixels")) {
		int out[3] = { 0, 0, 0 };
		const int n = seamless::HostPixelCheck(out);
		char buf[96];
		snprintf(buf, sizeof(buf), "ok %d windows %d drawn %d unread %d", n, out[0], out[1], out[2]);
		return buf;
	}
	if (!strcmp(cmd, "seamless") && !strcmp(args, "colours")) {
		static char buf[2048];
		return seamless::HostPixelReport(buf, sizeof(buf));
	}
	if (!strcmp(cmd, "seamless")) {
		const seamless::TickInfo t = seamless::GetTickInfo();
		char buf[160];
		snprintf(buf, sizeof(buf), "ok win %d %d guest %d %d opaque %d desktop %d button %d menu %d space %d auto %d", t.win_x, t.win_y, t.guest_x, t.guest_y,
			(int)t.opaque, (int)seamless::ShowDesktop(), (int)seamless::GuestButtonDown(), (int)seamless::MenuOpen(),
			(int)seamless::space_mode | (seamless::debug_space ? 2 : 0),
			(int)seamless::auto_desktop.Owned() | (seamless::auto_desktop.Enabled() ? 2 : 0));
		return buf;
	}
	if (!strcmp(cmd, "autodesktop")) {
		seamless::auto_desktop.Enable(!strcmp(args, "on"));
		return "ok";
	}
	if (!strcmp(cmd, "debug")) {
		char what[32] = "", val[8] = "";
		if (sscanf(args, "%31s %7s", what, val) != 2)
			return "err usage: debug noraise|nooverlay|space|dragcheck|active on|off";
		const bool on = !strcmp(val, "on");
		if (!strcmp(what, "noraise")) seamless::debug_no_raise = on;
		else if (!strcmp(what, "nooverlay")) seamless::debug_no_overlay = on;
		else if (!strcmp(what, "space")) seamless::debug_space = on;
		else if (!strcmp(what, "dragcheck")) seamless::debug_drag_check = on;
		else if (!strcmp(what, "active")) seamless::debug_active = on;
		else return "err usage: debug noraise|nooverlay|space|dragcheck|active on|off";
		return "ok";
	}
	if (!strcmp(cmd, "fps")) {
		long x = 0, y = 0, w = 0, ms = 0;
		const VideoInfo &vi = VModes[cur_mode];
		const int bpp = vi.viAppleMode == APPLE_32_BIT ? 4 : (vi.viAppleMode == APPLE_16_BIT ? 2 : 1);
		if (sscanf(args, "%li %li %li %li", &x, &y, &w, &ms) != 4 || x < 0 || y < 0 || w < 1 || w > 2048
			|| x + w > vi.viXsize || y >= vi.viYsize || ms < 1 || ms > 60000)
			return "err usage: fps X Y W MS";
		// The row is read straight from the frame buffer, twice a
		// millisecond. One row is written quickly enough that a frame
		// counts once; two frames that look the same there count as one.
		const uint8 *row = Mac2HostAddr(screen_base + y * vi.viRowBytes + x * bpp);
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
		char reply[64];
		snprintf(reply, sizeof(reply), "ok %ld %ld", changes, ms);
		return reply;
	}

	if (!strcmp(cmd, "peek")) {
		unsigned long addr = 0, len = 0;
		if (sscanf(args, "%li %li", (long *)&addr, (long *)&len) != 2 || len == 0 || len > 1024)
			return "err usage: peek ADDR LEN (LEN 1..1024)";
		// Only low memory, RAM and ROM are mapped; anything else would fault
		const unsigned long end = addr + len;
		const bool in_low = end <= 0x3000;
		const bool in_ram = addr >= RAMBase && end <= (unsigned long)RAMBase + RAMSize;
		const bool in_rom = addr >= ROMBase && end <= (unsigned long)ROMBase + ROM_AREA_SIZE;
		if (!in_low && !in_ram && !in_rom)
			return "err address not mapped";
		std::string r = "ok ";
		char hex[4];
		for (unsigned long i = 0; i < len; i++) {
			snprintf(hex, sizeof(hex), "%02x", ReadMacInt8((uint32)(addr + i)));
			r += hex;
		}
		return r;
	}
	if (!strcmp(cmd, "poke")) {
		unsigned long addr = 0;
		char hex[40] = "";
		if (sscanf(args, "%li %39s", (long *)&addr, hex) != 2 || strlen(hex) % 2 || strlen(hex) > 32)
			return "err usage: poke ADDR HEXBYTES (1..16 bytes)";
		const unsigned long len = strlen(hex) / 2, end = addr + len;
		if (!(end <= 0x3000 || (addr >= RAMBase && end <= (unsigned long)RAMBase + RAMSize)))
			return "err address not low memory or RAM";
		uint8 bytes[16];
		for (unsigned long i = 0; i < len; i++) {
			unsigned int b;
			if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) || sscanf(hex + 2 * i, "%2x", &b) != 1)
				return "err bad hex";
			bytes[i] = (uint8)b;
		}
		for (unsigned long i = 0; i < len; i++)
			WriteMacInt8((uint32)(addr + i), bytes[i]);
		return "ok";
	}
	if (!strcmp(cmd, "regs")) {
		// regs: pc, lr, ctr, r1, r2, then the return addresses saved along
		// the stack's back chain (PowerOpen: back chain at 0, saved LR at 8)
		uint32 r[5];
		GetGuestRegisters(r);
		char reply[256];
		char *p = reply;
		p += snprintf(p, sizeof(reply), "ok pc=%08x lr=%08x ctr=%08x r1=%08x r2=%08x chain", r[0], r[1], r[2], r[3], r[4]);
		uint32 sp = r[3];
		for (int i = 0; i < 12; i++) {
			if ((sp & 3) || sp < RAMBase || sp + 12 > RAMBase + RAMSize)
				break;
			const uint32 next = ReadMacInt32(sp);
			if (next <= sp)
				break;
			sp = next;
			if ((sp & 3) || sp < RAMBase || sp + 12 > RAMBase + RAMSize)
				break;
			p += snprintf(p, reply + sizeof(reply) - p, " %08x", ReadMacInt32(sp + 8));
		}
		return reply;
	}
	if (!strcmp(cmd, "shot")) {
		const bool raw = !strncmp(args, "raw ", 4);
		if (sscanf(raw ? args + 4 : args, " %1023[^\r\n]", path) != 1) return "err usage: shot [raw] PATH";
		return write_bmp(path, raw) ? "ok" : "err capture failed";
	}
	return "err unknown command";
}

static void serve(sock_t s)
{
	std::string buf;
	char tmp[512];
	for (;;) {
		int n = recv(s, tmp, sizeof(tmp), 0);
		if (n <= 0)
			break;
		buf.append(tmp, n);
		size_t pos;
		while ((pos = buf.find('\n')) != std::string::npos) {
			std::string line = buf.substr(0, pos);
			buf.erase(0, pos + 1);
			if (!line.empty() && line[line.size() - 1] == '\r')
				line.erase(line.size() - 1);
			if (line == "quit") {
				CLOSESOCK(s);
				return;
			}
			std::string reply = handle(line) + "\n";
			send(s, reply.c_str(), (int)reply.size(), 0);
		}
	}
	CLOSESOCK(s);
}

#ifdef _WIN32
static DWORD WINAPI accept_loop(LPVOID)
#else
static void *accept_loop(void *)
#endif
{
	while (running) {
		sock_t s = accept(listen_sock, NULL, NULL);
		if (s == INVALID_SOCKET)
			break;
		serve(s);		// One client at a time is enough for test scripts
	}
	return 0;
}


/*
 *  Initialization
 */

void TestCtlInit(void)
{
	int port = PrefsFindInt32("testctl");
	if (port <= 0 || port > 65535)
		return;

#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return;
#endif

	listen_sock = socket(AF_INET, SOCK_STREAM, 0);
	if (listen_sock == INVALID_SOCKET)
		return;
	int one = 1;
	setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons((uint16)port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);	// Never reachable from other machines
	if (bind(listen_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listen_sock, 1) != 0) {
		fprintf(stderr, "testctl: cannot listen on 127.0.0.1:%d\n", port);
		CLOSESOCK(listen_sock);
		listen_sock = INVALID_SOCKET;
		return;
	}

	running = true;
#ifdef _WIN32
	CreateThread(NULL, 0, accept_loop, NULL, 0, NULL);
#else
	pthread_t t;
	pthread_create(&t, NULL, accept_loop, NULL);
	pthread_detach(t);
#endif
	fprintf(stderr, "testctl: listening on 127.0.0.1:%d\n", port);
}

void TestCtlExit(void)
{
	running = false;
	if (listen_sock != INVALID_SOCKET) {
		CLOSESOCK(listen_sock);
		listen_sock = INVALID_SOCKET;
	}
}
