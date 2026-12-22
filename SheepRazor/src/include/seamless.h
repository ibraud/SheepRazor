/*
 *  seamless.h - Seamless window mode: guest window tracking and screen mask
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef SEAMLESS_H
#define SEAMLESS_H

// The integer types: the emulator's, or the same from <stdint.h> where the
// pure part is built by itself (tests/seamless)
#ifdef SEAMLESS_NO_GUEST
#include <stdint.h>
typedef uint8_t uint8; typedef int16_t int16; typedef uint16_t uint16;
typedef uint32_t uint32; typedef uint64_t uint64;
#else
#include "sysdeps.h"
#endif

#include <stddef.h>
#include <string>
#include <vector>

struct M68kRegisters;

namespace seamless {

// One visible guest window, in guest screen coordinates
struct Window {
	uint32 addr;				// Guest address of the window record (stable identity)
	uint32 app_layer;			// Guest address of the owning application's layer
	int16 top, left, bottom, right;	// Bounds of the structure region
	int16 content_top;			// Top of the content region (below the title bar)
	bool hilited;
	bool floating;				// In the layer of system windows that float above all applications
	std::string title;			// MacRoman bytes
	std::vector<uint8> region;	// Raw QuickDraw structure region
};

// A rectangle that changed, in guest screen coordinates (empty if w == 0)
struct Rect { int x, y, w, h; };

// --- Pure helpers (no guest access; unit tested) ---

// Rasterise a QuickDraw region: call span(y, x0, x1) for every run of
// pixels inside it, clipped to width x height. Returns false if the data is
// malformed.
typedef void (*SpanFunc)(void *ctx, int y, int x0, int x1);
bool RasteriseRegion(const uint8 *rgn, size_t size, int width, int height, SpanFunc span, void *ctx);

// Given the windows as the host has them stacked ('have') and as the guest
// wants them ('want'), both front to back, return the windows to raise, in
// the order to raise them, so that the host matches the guest. As few as
// possible are raised: windows of other applications that sit between the
// ones left alone stay where they are.
std::vector<uint32> PlanRaises(const std::vector<uint32> &have, const std::vector<uint32> &want);

// The standard screen sizes (640x480 to 1600x1200) that fit on a guest
// screen of dw x dh without being that size: written to ws/hs, smallest
// first, at most 'max' of them; their number is returned.
int StandardModes(int dw, int dh, int *ws, int *hs, int max);

// A guest screen of gw x gh shown on a host window of win_w x win_h points
// at 'density' pixels a point, scaled to fit with its aspect kept and
// centred (letterboxed), as SDL's logical presentation does it; with
// 'integer', at a whole number of pixels per guest pixel. The result is in
// window points.
struct FitRect { float x, y, w, h; };
FitRect FitScreen(int win_w, int win_h, float density, int gw, int gh, bool integer);

// A host point (window coordinates, points) to the guest pixel under it,
// clamped to the guest screen
void FitToGuest(const FitRect &fit, int gw, int gh, float px, float py, int &gx, int &gy);

// The guest screen on a display display_h points tall whose host menu bar
// is host_mbar points tall, and the guest's guest_mbar. Returns the rows
// of the overlay above the guest screen, so that both menu bars end on the
// same row, and sets 'h' to the guest screen's height: the rest of the
// display, to its bottom edge. (Below a camera housing, part of the guest's
// menu bar is then behind it; desktop mode gives the guest a size of its
// own there, see SpaceLayout().)
int LayoutRows(int display_h, int host_mbar, int guest_mbar, int &h);

// What the guest screen's size follows (unit tested):
//   space    desktop mode's full-screen Space: 0 the overlay is not in it,
//            1 it is there (reached), 2 it is on its way in or out
//   by_user  no program has the whole screen, and desktop mode, if on, is
//            the user's (hotkey-F2), not turned on for a program that
//            hides the guest's menu bar
//   program  a program has set the guest's resolution (program mode)
// FOLLOW_NONE leaves the guest's size as it is: a program's, or the one a
// program took the whole screen at (it is not switched under the program,
// in desktop mode or out of it), or on the way into the Space or out of it.
enum Follow { FOLLOW_NONE, FOLLOW_DISPLAY, FOLLOW_SPACE };
Follow LayoutFollows(int space, bool by_user, bool program);

// The guest screen in desktop mode's full-screen Space (unit tested), from
// seamless mode's (w x h with 'top' rows above it) and the Space's size as
// the overlay has it there (space_w x space_h points, 0 not known yet).
// Kept where the Space has room for it; else the Space's size, with no rows
// above it: below a camera housing, where the Space starts below the
// housing, the guest is shown 1:1 with its menu bar below it. Returns the
// rows above the guest screen, and sets w, h.
int SpaceLayout(int space_w, int space_h, int top, int &w, int &h);

// The rows of the overlay shown above the guest screen in a window
// win_h points tall: 'top' at the overlay's own size, as many as there is
// room for in a window not that tall (desktop mode's full-screen Space), so
// that the guest screen is not scaled to make room for them.
int BandRows(int win_h, int gh, int top);

// A point of the overlay (window points from its top left) on the guest
// screen. The overlay shows the guest screen of gw x gh with 'rows' rows
// above it, scaled to fit its win_w x win_h points as FitScreen() places a
// screen of gw x (gh + rows). Not clamped: a point off the guest screen
// gives coordinates off it. A point in the rows above the guest screen,
// within its width, is on its first row (the guest menu bar).
void OverlayToGuest(int win_w, int win_h, float density, int gw, int gh, int rows, bool integer,
	float px, float py, int &gx, int &gy);

// The opacity mask inside one rectangle, with what a drag has drawn (see
// seamless.cpp). Returns the bounding box of the mask pixels that changed.
Rect MaskRect(int width, int rx0, int ry0, int rx1, int ry1, const uint8 *base, uint8 *mask, uint8 *prev,
	const uint8 *fb, int pitch, const uint32 *ref, const uint16 *own, const uint16 *was, bool per_win);

// --- Guest-facing API (emulation thread only) ---

// Read the guest window tree. Fills 'out' front to back with visible
// windows. Returns false, leaving 'out' untouched, if the guest structures
// could not be read consistently.
bool ReadWindows(std::vector<Window> &out);

// Rebuild the opacity mask for a guest screen of the given size.
// 'fb' is the guest frame buffer (32 bits per pixel) and 'pitch' its row
// size in bytes; pass NULL if the depth is not 32 bits.
// 'changed', if given, bounds what may differ in 'fb' from the call before;
// during a drag only that part of the frame is compared again.
// Returns the bounding rectangle of mask pixels that changed.
Rect Update(int width, int height, const uint8 *fb, int pitch, const Rect *changed = NULL);

// Mask of the last Update(): one byte per pixel, 0 = transparent.
const uint8 *Mask(void);

// Per-window mode: windows are left out of the mask, because each one gets
// a host window of its own. Call before the first Update().
void SetPerWindow(bool on);

// State of the last Update(), for the per-window host side:
// the visible windows front to back, a map giving for every pixel the
// 1-based index into that list of the window showing there (0 = none), and
// a counter that changes whenever either of them does.
const std::vector<Window> &Windows(void);
const uint16 *OwnerMap(void);
uint32 Generation(void);

// --- More than one guest display ---
//
// Everything above works on one "canvas": the bounding box of the guest's
// displays. Canvas coordinates are guest global coordinates less the
// canvas origin, which is negative or zero (the main display is at 0,0 in
// the guest, and others may lie left of it or above it). With one display
// the canvas is that display and the origin 0,0.
struct Display {
	int x, y, w, h;				// On the canvas
	int host_x, host_y;			// Host position of its top left corner
};

// The displays, the main one first, and the canvas origin in guest global
// coordinates. Call before Update() whenever they change.
void SetDisplays(const std::vector<Display> &displays, int origin_x, int origin_y);
const std::vector<Display> &Displays(void);
int OriginX(void);
int OriginY(void);

// The same, for another thread (the test channel): at most 'max' displays
// copied to 'out', their number returned. Plain values, read without a
// lock, as GetTickInfo() is: a copy taken while they change can be half old.
int DisplaysCopy(Display *out, int max, int &origin_x, int &origin_y);

// The guest's device list, read from its memory (emulation thread only)
struct GuestDisplay {
	int refnum;					// Driver reference number
	int top, left, bottom, right;	// Guest global coordinates
	bool active, main;
	uint32 base;				// Frame buffer (guest address)
	int row_bytes, depth;
};
bool ReadGuestDisplays(std::vector<GuestDisplay> &out);

// Move a raw QuickDraw region by dx,dy in place (unit tested)
void OffsetRegion(std::vector<uint8> &rgn, int dx, int dy);

// Desktop mode on its own for a program that takes the whole screen, such
// as a full-screen game: on while the guest's menu bar is hidden, off when
// it is back (unit tested). Tick() is called once a tick with
//   hidden   the guest hides the menu bar it has shown since it started
//            (MBarHeight 0, no menu open),
//   desktop  desktop mode is on,
//   settled  a switch may happen now (the application is active, the Space
//            is neither on its way in nor out, no button held),
// and says whether to turn desktop mode on (+1) or off (-1). Each way waits
// for the menu bar to stay so a while, and after a switch the next one
// waits too: going into the Space and out of it is a visible animation.
// MBarHeight is kept per process, and the tick reads the current one's:
// background processes, given a turn of a tick or two, read the other way.
// So a run of the other value up to GLITCH_TICKS long does not count.
// Desktop mode is turned off only if this turned it on: if the user had
// it on already, or turns it off or on meanwhile, it is theirs. Turned off
// by them while the program runs, it stays off until the menu bar is back.
// ProgramHasScreen() says whether a program has the whole screen: from the
// menu bar hidden ENTER_TICKS to it shown LEAVE_TICKS, whatever desktop
// mode does (Ctrl-F2 out of it does not end it), and never while disabled.
class AutoDesktop {
public:
	enum { ENTER_TICKS = 30, LEAVE_TICKS = 90, REST_TICKS = 120, GLITCH_TICKS = 6 };
	AutoDesktop() : enabled(true), owned(false), refused(false), hidden(false), screen(false), run(0), contrary(0), rest(0) {}
	int Tick(bool hidden_now, bool desktop, bool settled);
	void Enable(bool on) { enabled = on; }
	bool Enabled(void) const { return enabled; }
	bool Owned(void) const { return owned; }
	bool ProgramHasScreen(void) const { return enabled && screen; }
	// The menu bar as Tick sees it, short runs of the other value left out
	bool Hidden(void) const { return hidden; }
	// Desktop mode, on for another reason, is to end as if turned on here:
	// once the menu bar is back (program mode handing over as it ends)
	void Adopt(void) { owned = true; refused = false; }
private:
	bool enabled, owned, refused;
	bool hidden;			// The menu bar, short runs of the other value left out
	bool screen;			// A program has the whole screen
	int run;				// Ticks it has been so
	int contrary;			// Ticks the other value has been read in a row
	int rest;
};
extern AutoDesktop auto_desktop;

// Is a host window piece held back (made, but not shown)? (unit tested)
//   display        the piece's display, 0 the main one
//   space          desktop mode: the main display's guest screen is in a
//                  full-screen Space, and the Space alone shows it there
//   program        a program has the whole screen (ProgramHasScreen()):
//                  the other displays show the host's desktop, not what the
//                  program covers them with (DrawSprocket's black)
//   made_in_space  the piece was made during this desktop mode (the host
//                  would put a window shown now into the Space)
bool HoldPiece(int display, bool space, bool program, bool made_in_space);

// How many of the guest's top rows the overlay keeps for its menu bar
// (unit tested), from MBarHeight. At 0 (a contextual menu open, a program
// hiding the bar, a restart) it is the height the bar last had: those rows
// cover the host's menu bar. last is that height, kept by the caller
// (start it at 20).
int MenuBarRows(int mbar_height, int &last);

// Whether the overlay shows an empty menu bar in the guest's place (unit
// tested). drawn: the guest's own has been up since it started; seen: a menu
// bar is on the guest screen. Through a restart (Mac OS 9.0.4) the bar of
// before can stay seen while the guest paints its desktop over the rows with
// MBarHeight -1 or 0, so a bar seen counts only once the height is set.
bool BlankMenuBar(bool drawn, bool seen, int mbar_height);

// Show the whole guest screen, desktop included, in the overlay (any thread).
void SetShowDesktop(bool on);
bool ShowDesktop(void);

// MacRoman text to UTF-8
std::string MacRomanToUTF8(const std::string &mac);

// Is a guest menu open?
bool MenuOpen(void);

// Does the guest show anything at this pixel (window, menu bar, menu)?
bool HitAt(int x, int y);

// Is the given guest pixel opaque? Safe to call from any thread.
bool OpaqueAt(int x, int y);

// --- Calls into the guest ---
//
// Window Manager calls are only safe from inside an application's event
// loop, so seamless mode hooks the guest's event filter (low memory
// jGNEFilter) and carries requests out there, in the context of the
// application that owns the window.

// Hands the core its table of the routines below that the guest's patched
// code reaches through EMUL_OP (core_hooks.h); at start-up
void RegisterCoreHooks(void);

// The guest is resetting; the hook is gone.
void GuestReset(void);
uint32 ResetCount(void);		// How often that has happened

// Called from the hook, in the context of whichever application is
// fetching an event.
void GuestEventFilter(const M68kRegisters *regs);
void GuestSysError(const M68kRegisters *regs);

// Called when an application is about to call WaitNextEvent, with the
// guest stack pointer. Keeps the front application's sleep short so that a
// pointer the application draws itself follows the host pointer.
void GuestWaitNextEvent(uint32 sp);

// Window mode (any screen but seamless): once a tick, from the guest's
// 60 Hz interrupt. Installs the WaitNextEvent routine alone, once the
// guest is up, and notes the pointer's moves for it.
void WindowModeTick(void);

// Has the hook run recently? Requests are only carried out if so.
bool GuestHookAlive(void);

// Ask the guest to bring a window, and its application, to the front.
// Returns false if the hook is not alive. The request is dropped if the
// owning application does not fetch an event within about two seconds.
bool RequestSelect(uint32 window, uint32 app_layer);

// Is the guest mouse button currently held?
bool GuestButtonDown(void);

// What the video driver last computed for the host pointer (for tests)
// Diagnostics. DebugLog() writes a time-stamped line to the file named by
// the SEAMLESS_LOG environment variable, if set. The two switches are for
// narrowing down a fault from a test script.
void DebugLog(const char *fmt, ...);
extern bool debug_no_raise;		// Never raise host windows or forward host raises
extern bool debug_no_overlay;	// Keep the overlay window hidden
extern bool debug_drag_check;	// Check the drag mask made by rectangle against the whole frame
extern bool debug_active;		// Windows: act as the foreground application without being it (tests)

// The whole guest screen is being shown in a full-screen Space of its own.
// The per-window host windows are left alone meanwhile: no restacking, no
// raises forwarded to the guest, and windows made meanwhile are held back
// (not shown) until it is over, as the host would show them in that Space,
// over the guest screen.
extern bool space_mode;
extern bool debug_space;		// For tests: the host windows act as if space_mode were on
// The guest's main display is at a program's size, smaller than the host
// display's (a game at 640x480): the guest screen is shown scaled in the
// overlay, and the host windows are left alone as with space_mode
extern volatile bool program_mode;

// The SEAMLESS_DEBUG environment variable sets the switches above from the
// start, before any host window is made: a comma list of noraise, nooverlay
// and space. With nooverlay the overlay window is made hidden. A test that
// must show nothing on the host's screen starts with "space,nooverlay".
// Read once; the video driver calls it before it makes the overlay.
void DebugSwitchesFromEnv(void);

// Set around a HostFrame() call made between two guest ticks: bring the
// windows' pixels up to date and do nothing else.
extern bool host_pixels_only;

struct TickInfo {
	int win_x, win_y;			// Host position of the overlay window
	int guest_x, guest_y;		// Host pointer mapped to guest coordinates
	bool opaque;				// Does the overlay take clicks there?
};
void SetTickInfo(const TickInfo &info);
TickInfo GetTickInfo(void);

// Trial: a call to the guest's Display Manager, made the next time an
// application fetches an event. op 1 move to x,y; 2 disable; 3 enable;
// 4 make main. The result is 1 while pending, else the guest's error code.
void RequestDisplayCall(int op, int refnum, int x, int y);
int DisplayCallResult(void);

}

#endif
