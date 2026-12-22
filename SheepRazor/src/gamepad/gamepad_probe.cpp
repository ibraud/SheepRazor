/*
 *  gamepad_probe.cpp - The Gamepad Probe: a guest application that checks
 *  the gamepad driver's whole path
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 *  The application itself (tools/gamepad/mkdriver.py makes it) is a stub
 *  that enters the emulator; what it does is here, as calls to the Toolbox
 *  and to InputSprocket in the guest.
 *
 *  Opened by hand, it lists InputSprocket's devices and shows the values of
 *  our devices' elements, as ISp reads them, in a window until a key,
 *  File > Quit or the close box quits it. With GAMEPAD_PROBE=test
 *  in the emulator's environment it runs a scripted check instead, with a
 *  virtual controller of its own, and writes PASS or FAIL to GAMEPAD_LOG.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "gamepad.h"
#include "gamepad_model.h"
#include "gamepad_host.h"
#include "gamepad_guest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

using namespace gamepad;

namespace {

enum {
	// InterfaceLib
	P_INIT_GRAF, P_INIT_FONTS, P_INIT_WINDOWS, P_INIT_MENUS, P_TE_INIT, P_INIT_DIALOGS, P_INIT_CURSOR, P_DELAY,
	P_EXIT_TO_SHELL,
	P_NEW_CWINDOW, P_DISPOSE_WINDOW, P_SET_PORT, P_TEXT_FONT, P_TEXT_SIZE, P_MOVE_TO, P_DRAW_STRING,
	P_ERASE_RECT, P_WAIT_NEXT_EVENT, P_BEGIN_UPDATE, P_END_UPDATE, P_FIND_WINDOW, P_DRAG_WINDOW,
	P_TRACK_GO_AWAY, P_NEW_MENU, P_APPEND_MENU, P_INSERT_MENU, P_DRAW_MENU_BAR, P_MENU_SELECT, P_HILITE_MENU,
	// InputSprocketLib
	P_ISP_GET_VERSION, P_ISP_STARTUP, P_ISP_SHUTDOWN, P_ISP_DEVICES_EXTRACT, P_ISP_DEVICE_GET_DEFINITION,
	P_ISP_DEVICE_GET_ELEMENT_LIST, P_ISP_ELEMENT_LIST_EXTRACT, P_ISP_ELEMENT_GET_INFO,
	P_ISP_ELEMENT_NEW_VIRTUAL_FROM_NEEDS, P_ISP_ELEMENT_DISPOSE_VIRTUAL, P_ISP_INIT, P_ISP_STOP,
	P_ISP_ELEMENT_GET_SIMPLE_STATE, P_ISP_TICKLE, P_ISP_DEVICES_ACTIVATE_CLASS,
	P_IMPORT_COUNT
};
// mkdriver.py reads this list and checks its own names against it
static_assert(P_EXIT_TO_SHELL == 8, "mkdriver.py's stub calls the ninth import");
static_assert((int)P_IMPORT_COUNT == (int)GAMEPAD_PROBE_IMPORT_COUNT, "gamepad_stub.h counts the probe's imports");
static_assert(GAMEPAD_PROBE_IMPORTS + 4 * GAMEPAD_PROBE_IMPORT_COUNT <= GAMEPAD_PROBE_STUB_HEADER &&
	GAMEPAD_PROBE_STUB_HEADER + 8 <= GAMEPAD_PROBE_QD &&
	GAMEPAD_PROBE_QD + 206 <= GAMEPAD_PROBE_SCRATCH, "the probe's data section overlaps");

// Its scratch room
enum {
	PS_DELAY = 0,				// Delay's result
	PS_COUNT = 4,
	PS_DEVICES = 8,				// 16 references
	PS_LIST = 72,
	PS_ELEMENTS = 76,			// 32 references
	PS_INFO = 256,				// An element's info
	PS_NEEDS = 1024,			// 5 needs
	PS_VIRTUAL = 1600,			// Their 5 virtual elements
	PS_VALUE = 1632,
	PS_DEFINITION = 1640,		// A device's definition
	PS_EVENT = 1736,			// An EventRecord
	PS_WINDOW = 1752,			// FindWindow's window
	PS_RECT = 1760,
	PS_BOUNDS = 1768,			// Where the window may be dragged
	PS_TEXT = 1776,				// A Str255
	PS_MENU_TITLE = 2032,		// Str15s
	PS_MENU_ITEM = 2048,
	PS_END = 2064
};
static_assert((int)PS_END <= (int)GAMEPAD_PROBE_SCRATCH_SIZE, "the probe's scratch room is too small");

uint32 p_import(uint32 toc, int which)
{
	return ReadMacInt32(toc + GAMEPAD_PROBE_IMPORTS + 4 * which);
}

uint32 p_scratch(uint32 toc, int at)
{
	return toc + GAMEPAD_PROBE_SCRATCH + at;
}

void p_delay(uint32 toc, int ticks)
{
	call_macos2(p_import(toc, P_DELAY), ticks, p_scratch(toc, PS_DELAY));
}

void write_rect(uint32 r, int top, int left, int bottom, int right)
{
	WriteMacInt16(r, top);
	WriteMacInt16(r + 2, left);
	WriteMacInt16(r + 4, bottom);
	WriteMacInt16(r + 6, right);
}

// An element's value as ISp gives it; unread if ISp gives nothing
uint32 read_element(uint32 toc, uint32 element, uint32 unread)
{
	const uint32 value_p = p_scratch(toc, PS_VALUE);
	WriteMacInt32(value_p, unread);
	call_macos2(p_import(toc, P_ISP_ELEMENT_GET_SIMPLE_STATE), element, value_p);
	return ReadMacInt32(value_p);
}

// ISp's devices now: how many it says (at most 16 are listed), and their references
uint32 extract_devices(uint32 toc, std::vector<uint32> &refs, int16 *err = NULL)
{
	const uint32 count_p = p_scratch(toc, PS_COUNT), devices = p_scratch(toc, PS_DEVICES);
	WriteMacInt32(count_p, 0);
	const int16 e = (int16)call_macos3(p_import(toc, P_ISP_DEVICES_EXTRACT), 16, count_p, devices);
	if (err)
		*err = e;
	const uint32 count = ReadMacInt32(count_p);
	refs.clear();
	for (uint32 i = 0; i < count && i < 16; i++)
		refs.push_back(ReadMacInt32(devices + 4 * i));
	return count;
}

// A device's definition, read into the scratch room; returns its address
uint32 read_definition(uint32 toc, uint32 device)
{
	const uint32 def = p_scratch(toc, PS_DEFINITION);
	Mac_memset(def, 0, DEVICE_DEF_SIZE);
	call_macos3(p_import(toc, P_ISP_DEVICE_GET_DEFINITION), device, DEVICE_DEF_SIZE, def);
	return def;
}

// One of InputSprocket's devices; the elements only for ours
struct ProbeDevice {
	uint32 ref;
	std::string name;
	uint32 cls, identifier;
	std::vector<uint32> elements, kinds, labels, values;
	std::vector<std::string> names;
	std::vector<bool> read;
};

// One of our devices' elements, written to the log
void list_elements(uint32 toc, ProbeDevice &d)
{
	const uint32 count_p = p_scratch(toc, PS_COUNT), list_p = p_scratch(toc, PS_LIST);
	const uint32 elements = p_scratch(toc, PS_ELEMENTS), info = p_scratch(toc, PS_INFO);
	WriteMacInt32(list_p, 0);
	call_macos2(p_import(toc, P_ISP_DEVICE_GET_ELEMENT_LIST), d.ref, list_p);
	WriteMacInt32(count_p, 0);
	call_macos4(p_import(toc, P_ISP_ELEMENT_LIST_EXTRACT), ReadMacInt32(list_p), 32, count_p, elements);
	const uint32 nel = ReadMacInt32(count_p);
	glog("probe:   %u elements", nel);
	for (uint32 k = 0; k < nel && k < 32; k++) {
		const uint32 el = ReadMacInt32(elements + 4 * k);
		Mac_memset(info, 0, ELEMENT_INFO_SIZE);
		call_macos2(p_import(toc, P_ISP_ELEMENT_GET_INFO), el, info);
		d.elements.push_back(el);
		d.labels.push_back(ReadMacInt32(info));
		d.kinds.push_back(ReadMacInt32(info + 4));
		d.names.push_back(pstring(info + 8));
		d.values.push_back(0);
		d.read.push_back(false);
		glog("probe:   %s %s \"%s\"", fourcc(d.kinds.back()).c_str(), fourcc(d.labels.back()).c_str(),
			d.names.back().c_str());
	}
}

// The list of devices, written to the log
std::vector<ProbeDevice> probe_devices(uint32 toc)
{
	std::vector<ProbeDevice> out;
	std::vector<uint32> refs;
	int16 e;
	const uint32 ndev = extract_devices(toc, refs, &e);
	glog("probe: %u devices (%d)", ndev, e);
	for (size_t i = 0; i < refs.size(); i++) {
		ProbeDevice d;
		d.ref = refs[i];
		const uint32 def = read_definition(toc, d.ref);
		d.name = pstring(def);
		d.cls = ReadMacInt32(def + 64);
		d.identifier = ReadMacInt32(def + 68);
		glog("probe:  device %#x \"%s\" class %s identifier %s", d.ref, d.name.c_str(), fourcc(d.cls).c_str(),
			fourcc(d.identifier).c_str());
		if (d.identifier == OUR_IDENTIFIER)
			list_elements(toc, d);
		out.push_back(d);
	}
	return out;
}

int count_ours(const std::vector<ProbeDevice> &devices)
{
	int ours = 0;
	for (size_t i = 0; i < devices.size(); i++)
		ours += devices[i].identifier == OUR_IDENTIFIER;
	return ours;
}


/*
 *  Live: the window
 */

const int LIVE_LINE = 12, LIVE_MARGIN = 8, LIVE_COLUMN = 220;
const int LIVE_COLUMNS = 2;				// Of our devices shown
const int LIVE_LISTED = 8;				// Devices listed
const int LIVE_ROWS = 3 + LIVE_LISTED + 2 + S_COUNT;
const int LIVE_WIDTH = LIVE_COLUMNS * LIVE_COLUMN + LIVE_MARGIN, LIVE_HEIGHT = LIVE_ROWS * LIVE_LINE + LIVE_MARGIN;

// The Toolbox's numbers
const uint32 FILE_MENU = 128, QUIT_ITEM = 1;
enum { NULL_EVENT = 0, MOUSE_DOWN = 1, KEY_DOWN = 3, UPDATE_EVT = 6 };
enum { IN_MENU_BAR = 1, IN_DRAG = 4, IN_GO_AWAY = 6 };

struct Live {
	uint32 toc, s, window;
	std::vector<ProbeDevice> devices;
	std::vector<uint32> refs;			// ISp's list, to see it change
};

int live_y(int row)
{
	return LIVE_MARGIN + 10 + row * LIVE_LINE;
}

void live_text(Live &l, int column, int row, const std::string &text)
{
	const int x = LIVE_MARGIN + column * LIVE_COLUMN, y = live_y(row);
	const uint32 r = l.s + PS_RECT;
	write_rect(r, y - 10, x, y + 2, x + LIVE_COLUMN);
	call_macos1(p_import(l.toc, P_ERASE_RECT), r);
	call_macos2(p_import(l.toc, P_MOVE_TO), x, y);
	write_pstring(l.s + PS_TEXT, text, 255);
	call_macos1(p_import(l.toc, P_DRAW_STRING), l.s + PS_TEXT);
}

// The first row of our devices' elements
int live_first_row(const Live &l)
{
	const int listed = (int)l.devices.size() < LIVE_LISTED ? (int)l.devices.size() : LIVE_LISTED;
	return 2 + listed + 1;
}

std::string live_element(const ProbeDevice &d, size_t k)
{
	char s[80];
	snprintf(s, sizeof(s), "%-19.19s %s", d.names[k].c_str(), value_text(d.kinds[k], d.labels[k], d.values[k]).c_str());
	return s;
}

void live_draw_all(Live &l)
{
	const uint32 r = l.s + PS_RECT;
	write_rect(r, 0, 0, LIVE_HEIGHT, LIVE_WIDTH);
	call_macos1(p_import(l.toc, P_ERASE_RECT), r);
	live_text(l, 0, 0, "Any key, File > Quit or the close box quits.");
	char line[120];
	snprintf(line, sizeof(line), "InputSprocket's devices (%d):", (int)l.devices.size());
	live_text(l, 0, 1, line);
	for (int i = 0; i < (int)l.devices.size() && i < LIVE_LISTED; i++) {
		const ProbeDevice &d = l.devices[i];
		snprintf(line, sizeof(line), "  %.40s  (%s%s)", d.name.c_str(), fourcc(d.cls).c_str(),
			d.identifier == OUR_IDENTIFIER ? ", a host controller" : "");
		live_text(l, 0, 2 + i, line);
	}
	const int top = live_first_row(l);
	if (!count_ours(l.devices))
		live_text(l, 0, top, "No host controller yet. Connect one, or turn it on.");
	int column = 0;
	for (size_t i = 0; i < l.devices.size() && column < LIVE_COLUMNS; i++) {
		const ProbeDevice &d = l.devices[i];
		if (d.identifier != OUR_IDENTIFIER)
			continue;
		live_text(l, column, top, d.name.substr(0, 34));
		for (size_t k = 0; k < d.elements.size() && (int)k < S_COUNT; k++)
			if (d.read[k])
				live_text(l, column, top + 1 + (int)k, live_element(d, k));
		column++;
	}
}

// Reads our devices' elements; draws and logs those that changed
void live_read(Live &l)
{
	const int top = live_first_row(l);
	int column = 0, n = 0;
	for (size_t i = 0; i < l.devices.size(); i++) {
		ProbeDevice &d = l.devices[i];
		if (d.identifier != OUR_IDENTIFIER)
			continue;
		n++;
		std::string changed;
		for (size_t k = 0; k < d.elements.size(); k++) {
			const uint32 v = read_element(l.toc, d.elements[k], 0);
			if (d.read[k] && v == d.values[k])
				continue;
			d.values[k] = v;
			d.read[k] = true;
			if (column < LIVE_COLUMNS && (int)k < S_COUNT)
				live_text(l, column, top + 1 + (int)k, live_element(d, k));
			changed += changed.empty() ? "" : ", ";
			changed += d.names[k] + " " + value_text(d.kinds[k], d.labels[k], v);
		}
		if (!changed.empty())
			glog("probe: controller %d: %s", n, changed.c_str());
		column++;
	}
}

// Whether ISp's list of devices changed
bool live_devices_changed(Live &l)
{
	std::vector<uint32> refs;
	extract_devices(l.toc, refs);
	if (refs == l.refs)
		return false;
	l.refs = refs;
	return true;
}

// The window, below the menu bar, with a title bar and a close box. Room
// for every button a controller may have is more than a 640 by 480 screen
// holds: the window stops at the screen's foot (qd.screenBits.bounds.bottom).
bool live_open_window(Live &l)
{
	const uint32 r = l.s + PS_RECT, title = l.s + PS_TEXT;
	const int screen_bottom = (int16)ReadMacInt16(l.toc + GAMEPAD_PROBE_QD + 90);
	int bottom = 60 + LIVE_HEIGHT;
	if (screen_bottom > 200 && bottom > screen_bottom - 4)
		bottom = screen_bottom - 4;
	write_rect(r, 60, 40, bottom, 40 + LIVE_WIDTH);
	write_pstring(title, "Gamepad Probe", 63);
	const uint32 NO_GROW_DOC_PROC = 4, IN_FRONT = 0xffffffff;
	l.window = call_macos8(p_import(l.toc, P_NEW_CWINDOW), 0, r, title, 1, NO_GROW_DOC_PROC, IN_FRONT, 1, 0);
	if (!l.window)
		return false;
	const uint32 MONACO = 4;
	call_macos1(p_import(l.toc, P_SET_PORT), l.window);
	call_macos1(p_import(l.toc, P_TEXT_FONT), MONACO);
	call_macos1(p_import(l.toc, P_TEXT_SIZE), 9);
	write_rect(l.s + PS_BOUNDS, -32000, -32000, 32000, 32000);
	return true;
}

// File > Quit. Shut Down quits an application that takes no Apple events
// by choosing that item for it, so without it Shut Down stalls
void live_make_menu(Live &l)
{
	write_pstring(l.s + PS_MENU_TITLE, "File", 15);
	write_pstring(l.s + PS_MENU_ITEM, "Quit/Q", 15);
	const uint32 menu = call_macos2(p_import(l.toc, P_NEW_MENU), FILE_MENU, l.s + PS_MENU_TITLE);
	if (menu) {
		call_macos2(p_import(l.toc, P_APPEND_MENU), menu, l.s + PS_MENU_ITEM);
		call_macos2(p_import(l.toc, P_INSERT_MENU), menu, 0);
		call_macos(p_import(l.toc, P_DRAW_MENU_BAR));
	} else
		glog("probe: no menu");
}

// A click: the menu bar, the title bar or the close box. Returns true to quit.
bool live_click(Live &l, uint32 where)
{
	const uint32 toc = l.toc, which = l.s + PS_WINDOW;
	bool quit = false;
	WriteMacInt32(which, 0);
	const int16 part = (int16)call_macos2(p_import(toc, P_FIND_WINDOW), where, which);
	uint32 choice = 0;
	if (part == IN_MENU_BAR) {
		choice = call_macos1(p_import(toc, P_MENU_SELECT), where);
		call_macos1(p_import(toc, P_HILITE_MENU), 0);
		quit = choice == (FILE_MENU << 16 | QUIT_ITEM);
	} else if (part == IN_DRAG && ReadMacInt32(which) == l.window)
		call_macos3(p_import(toc, P_DRAG_WINDOW), l.window, where, l.s + PS_BOUNDS);
	else if (part == IN_GO_AWAY && ReadMacInt32(which) == l.window)
		quit = (call_macos2(p_import(toc, P_TRACK_GO_AWAY), l.window, where) & 0xff) != 0;
	glog("probe: click, part %d, menu choice %08x", part, choice);
	return quit;
}

// The event at ev. Returns true to quit.
bool live_event(Live &l, uint32 ev)
{
	const uint32 toc = l.toc;
	const uint32 message = ReadMacInt32(ev + 2), where = ReadMacInt32(ev + 10);
	const int what = ReadMacInt16(ev);
	switch (what) {
	case KEY_DOWN:
		glog("probe: key %#x", message & 0xffff);
		return true;
	case MOUSE_DOWN:
		return live_click(l, where);
	case UPDATE_EVT:
		if (message == l.window) {
			call_macos1(p_import(toc, P_SET_PORT), l.window);
			call_macos1(p_import(toc, P_BEGIN_UPDATE), l.window);
			live_draw_all(l);
			call_macos1(p_import(toc, P_END_UPDATE), l.window);
		}
		return false;
	default:
		if (what != NULL_EVENT)
			glog("probe: event %d, message %08x", what, message);
		return false;
	}
}

uint32 probe_live(uint32 toc)
{
	Live l;
	l.toc = toc;
	l.s = toc + GAMEPAD_PROBE_SCRATCH;
	int16 e = (int16)call_macos(p_import(toc, P_ISP_STARTUP));
	glog("probe: live view; ISpStartup %d", e);
	if (!live_open_window(l)) {
		glog("probe: no window");
		call_macos(p_import(toc, P_ISP_SHUTDOWN));
		return 0;
	}
	live_make_menu(l);

	const uint32 ev = l.s + PS_EVENT;
	const uint32 EVERY_EVENT = 0xffff, SLEEP_TICKS = 2;
	bool quit = false;
	while (!quit) {
		call_macos1(p_import(toc, P_SET_PORT), l.window);
		// The driver makes and drops devices when ISp tickles it, so look
		// at the list after that and before reading any element
		call_macos(p_import(toc, P_ISP_TICKLE));
		if (live_devices_changed(l)) {
			l.devices = probe_devices(toc);
			live_read(l);
			live_draw_all(l);
		} else
			live_read(l);

		if (call_macos4(p_import(toc, P_WAIT_NEXT_EVENT), EVERY_EVENT, ev, SLEEP_TICKS, 0) & 0xff)
			quit = live_event(l, ev);
	}
	call_macos1(p_import(toc, P_DISPOSE_WINDOW), l.window);
	call_macos(p_import(toc, P_ISP_SHUTDOWN));
	glog("probe: live view closed");
	return 0;
}


/*
 *  The scripted check
 */

const uint32 UNREAD = 0xdeadbeef;		// What a value reads when ISp gave none
const int NEEDS = 5;

struct Test {
	uint32 toc;
	uint32 needs, virt;					// The application's needs and their virtual elements
	int others;							// Host controllers besides the test pad
	int failures;
};

void tickle_after(uint32 toc, int ticks)
{
	p_delay(toc, ticks);
	call_macos(p_import(toc, P_ISP_TICKLE));
}

uint32 read_need(const Test &t, int i)
{
	return read_element(t.toc, ReadMacInt32(t.virt + 4 * i), UNREAD);
}

// Attaches the test pad and waits for SDL's thread to see it. Host
// controllers already there (others) are listed too, and stay through the
// unplugging later.
bool test_attach(Test &t)
{
	std::string err;
	if (!virtual_attach(err)) {
		glog("probe: FAIL, no virtual gamepad: %s", err.c_str());
		return false;
	}
	bool seen = false;
	for (int i = 0; i < 120 && !seen; i++) {
		seen = virtual_seen(t.others);
		if (!seen)
			p_delay(t.toc, 1);
	}
	glog("probe: virtual gamepad %s; %d other controllers", seen ? "seen" : "NOT seen by the event thread", t.others);
	return true;
}

// An application's needs: two axes, two buttons and a pad
void test_start_needs(Test &t)
{
	static const struct { const char *name; uint32 kind; uint32 label; } need_list[NEEDS] = {
		{"Turn", KIND_AXIS, four('x','a','x','i')},
		{"Move", KIND_AXIS, four('y','a','x','i')},
		{"Fire", KIND_BUTTON, four('f','i','r','e')},
		{"Jump", KIND_BUTTON, four('n','o','n','e')},
		{"Look", KIND_DPAD, four('p','o','v','h')},
	};
	const uint32 toc = t.toc;
	Mac_memset(t.needs, 0, NEED_SIZE * NEEDS);
	for (int i = 0; i < NEEDS; i++) {
		const uint32 n = t.needs + NEED_SIZE * i;
		write_pstring(n, need_list[i].name, 63);
		WriteMacInt32(n + 68, need_list[i].kind);
		WriteMacInt32(n + 72, need_list[i].label);
	}
	int16 e = (int16)call_macos4(p_import(toc, P_ISP_ELEMENT_NEW_VIRTUAL_FROM_NEEDS), NEEDS, t.needs, t.virt, 0);
	glog("probe: ISpElement_NewVirtualFromNeeds %d", e);
	const uint32 creator = four('S','R','p','b');
	e = (int16)call_macos8(p_import(toc, P_ISP_INIT), NEEDS, t.needs, t.virt, creator, creator, 0, 0, 0);
	glog("probe: ISpInit %d", e);
	e = (int16)call_macos1(p_import(toc, P_ISP_DEVICES_ACTIVATE_CLASS), CLASS_GAMEPAD);
	glog("probe: ISpDevices_ActivateClass %d", e);
}

// Moves the test pad's controls one at a time and reads the needs after each
void test_needs(Test &t)
{
	struct Step {
		const char *what;
		int axis, axis_value;			// -1: none
		int button, down;				// -1: none
		uint32 expect[NEEDS];
	};
	const uint32 MID = AXIS_MIDDLE;
	static const Step steps[] = {
		{"rest", -1, 0, -1, 0, {MID, MID, 0, 0, PAD_IDLE}},
		{"left stick right", AXIS_LEFT_X, 32767, -1, 0, {0xffffffff, MID, 0, 0, PAD_IDLE}},
		{"left stick up", AXIS_LEFT_Y, -32768, -1, 0, {0xffffffff, 0, 0, 0, PAD_IDLE}},
		{"south down", -1, 0, BUTTON_SOUTH, 1, {0xffffffff, 0, 1, 0, PAD_IDLE}},
		{"east down", -1, 0, BUTTON_EAST, 1, {0xffffffff, 0, 1, 1, PAD_IDLE}},
		{"pad up", -1, 0, BUTTON_DPAD_UP, 1, {0xffffffff, 0, 1, 1, PAD_UP}},
	};
	for (size_t k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
		const Step &st = steps[k];
		if (st.axis >= 0) virtual_axis(st.axis, st.axis_value);
		if (st.button >= 0) virtual_button(st.button, st.down != 0);
		tickle_after(t.toc, 10);
		uint32 got[NEEDS];
		bool ok = true;
		for (int i = 0; i < NEEDS; i++) {
			got[i] = read_need(t, i);
			if (got[i] != st.expect[i])
				ok = false;
		}
		t.failures += !ok;
		glog("probe: %-16s %s  turn %#010x move %#010x fire %u jump %u look %u", st.what, ok ? "ok  " : "FAIL",
			got[0], got[1], got[2], got[3], got[4]);
	}
	virtual_axis(AXIS_LEFT_X, 0);
	virtual_axis(AXIS_LEFT_Y, 0);
	virtual_button(BUTTON_SOUTH, false);
	virtual_button(BUTTON_EAST, false);
	virtual_button(BUTTON_DPAD_UP, false);
}

// The buttons only some controllers have: the test pad has Misc 1 and
// Misc 2, which follow the 18 in its device's list, and no paddles or
// touchpad. No need takes them, so read the device's own elements.
void test_extra_buttons(Test &t, const std::vector<ProbeDevice> &listed)
{
	const ProbeDevice *mine = NULL;
	for (size_t i = 0; i < listed.size(); i++)
		if (listed[i].identifier == OUR_IDENTIFIER && listed[i].name == VIRTUAL_NAME)
			mine = &listed[i];
	const size_t want_elements = S_STANDARD + 2;
	const bool count_ok = mine && mine->elements.size() == want_elements;
	glog("probe: extra buttons   %s  %d elements on the test pad's device (%d expected)", count_ok ? "ok  " : "FAIL",
		mine ? (int)mine->elements.size() : -1, (int)want_elements);
	t.failures += !count_ok;
	static const struct { const char *name; int button; } extra[2] = {
		{"Misc 1", BUTTON_MISC1}, {"Misc 2", BUTTON_MISC2}
	};
	for (int x = 0; x < 2; x++) {
		uint32 element = 0;
		for (size_t k = 0; mine && k < mine->elements.size(); k++)
			if (mine->names[k] == extra[x].name)
				element = mine->elements[k];
		uint32 v[3];
		for (int phase = 0; phase < 3; phase++) {		// Up, down, up
			if (phase)
				virtual_button(extra[x].button, phase == 1);
			tickle_after(t.toc, 10);
			v[phase] = element ? read_element(t.toc, element, UNREAD) : UNREAD;
		}
		const bool ok = element && v[0] == 0 && v[1] == 1 && v[2] == 0;
		glog("probe: %-16s %s  element %#x reads %u, %u when pressed, %u when let go", extra[x].name, ok ? "ok  " : "FAIL",
			element, v[0], v[1], v[2]);
		t.failures += !ok;
	}
}

// How many of ISp's devices are ours
int listed_ours(uint32 toc)
{
	std::vector<uint32> refs;
	extract_devices(toc, refs);
	int n = 0;
	for (size_t i = 0; i < refs.size(); i++)
		n += ReadMacInt32(read_definition(toc, refs[i]) + 68) == OUR_IDENTIFIER;
	return n;
}

// Tickles ISp for up to a second, until it lists this many of our devices;
// returns how many it lists at the end
int wait_for_ours(uint32 toc, int want)
{
	int n = -1;
	for (int i = 0; i < 60 && n != want; i++) {
		tickle_after(toc, 1);
		n = listed_ours(toc);
	}
	return n;
}

// Unplug the pad and plug it in again while the application runs, as
// people do: ISp should drop the device and then list it again
void test_replug(Test &t)
{
	const int FIRE = 2;
	virtual_button(BUTTON_SOUTH, true);	// Held as the pad is pulled out
	tickle_after(t.toc, 10);
	const uint32 held = read_need(t, FIRE);
	virtual_detach();
	const int unplugged = wait_for_ours(t.toc, t.others);
	const uint32 let_go = read_need(t, FIRE);
	const bool unplug_ok = unplugged == t.others && held == 1 && let_go == 0;
	glog("probe: unplugged       %s  %d of our devices listed (%d expected), Fire %u then %u",
		unplug_ok ? "ok  " : "FAIL", unplugged, t.others, held, let_go);
	t.failures += !unplug_ok;
	std::string err;
	if (!virtual_attach(err))
		glog("probe: no virtual gamepad again: %s", err.c_str());
	const int replugged = wait_for_ours(t.toc, t.others + 1);
	glog("probe: plugged in      %s  %d of our devices listed (%d expected)", replugged == t.others + 1 ? "ok  " : "FAIL",
		replugged, t.others + 1);
	t.failures += replugged != t.others + 1;

	// Whether ISp gives the new device the application's needs is ISp's
	// business; note what happens
	virtual_button(BUTTON_SOUTH, true);
	tickle_after(t.toc, 10);
	glog("probe: after plugging in, south reads %u on the Fire need (1: the needs followed the device)", read_need(t, FIRE));
	virtual_button(BUTTON_SOUTH, false);
}

uint32 probe_test(uint32 toc)
{
	Test t;
	t.toc = toc;
	t.needs = p_scratch(toc, PS_NEEDS);
	t.virt = p_scratch(toc, PS_VIRTUAL);
	t.others = 0;
	t.failures = 0;
	if (!test_attach(t))
		return 0;

	const uint32 version_p = p_scratch(toc, PS_COUNT);
	call_macos1(p_import(toc, P_ISP_GET_VERSION), version_p);	// A NumVersion, through a pointer in r3
	glog("probe: ISp version %08x", ReadMacInt32(version_p));
	const int16 e = (int16)call_macos(p_import(toc, P_ISP_STARTUP));
	glog("probe: ISpStartup %d", e);

	const std::vector<ProbeDevice> listed = probe_devices(toc);
	const int ours = count_ours(listed);
	test_start_needs(t);
	test_needs(t);
	test_extra_buttons(t, listed);
	test_replug(t);

	call_macos(p_import(toc, P_ISP_STOP));
	call_macos2(p_import(toc, P_ISP_ELEMENT_DISPOSE_VIRTUAL), NEEDS, t.virt);
	call_macos(p_import(toc, P_ISP_SHUTDOWN));
	virtual_detach();
	glog("probe: %s (%d of our devices, %d expected; %d failed steps)",
		ours == t.others + 1 && t.failures == 0 ? "PASS" : "FAIL", ours, t.others + 1, t.failures);
	return 0;
}

}	// namespace

uint32 gamepad::probe_main(uint32 toc)
{
	glog("probe: started (data at %#x)", toc);
	call_macos1(p_import(toc, P_INIT_GRAF), toc + GAMEPAD_PROBE_QD + 202);	// &qd.thePort
	call_macos(p_import(toc, P_INIT_FONTS));
	call_macos(p_import(toc, P_INIT_WINDOWS));
	call_macos(p_import(toc, P_INIT_MENUS));
	call_macos(p_import(toc, P_TE_INIT));
	call_macos1(p_import(toc, P_INIT_DIALOGS), 0);
	call_macos(p_import(toc, P_INIT_CURSOR));

	if (!host_enabled()) {
		glog("probe: FAIL, gamepad is off");
		return 0;
	}
	const char *mode = getenv("GAMEPAD_PROBE");
	if (mode && !strcmp(mode, "test"))
		return probe_test(toc);
	return probe_live(toc);
}
