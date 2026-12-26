/*
 *  test_driver.cpp - The gamepad driver's guest side against a stand-in
 *  InputSprocket, without SDL, a ROM or a guest
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Builds SheepRazor/src/gamepad/gamepad.cpp with the stand-ins in stubs/.
 *  Guest memory, the calls into the guest (InputSprocket's routines, which
 *  write down what they were asked) and the host's controllers
 *  (gamepad_host.h) are this file's. The test calls GamepadDispatch as the
 *  driver's stubs do and compares what InputSprocket was asked with what
 *  the driver asked of the real one in a scripted Gamepad Probe run.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "thunks.h"
#include "prefs.h"
#include "macos_util.h"
#include "gamepad.h"
#include "gamepad_model.h"
#include "gamepad_host.h"
#include "gamepad_guest.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace gamepad;

// --- Guest memory ---

static uint8 mem[0x20000];

uint32 ReadMacInt8(uint32 a) { return mem[a]; }
uint32 ReadMacInt16(uint32 a) { return mem[a] << 8 | mem[a + 1]; }
uint32 ReadMacInt32(uint32 a) { return (uint32)mem[a] << 24 | mem[a + 1] << 16 | mem[a + 2] << 8 | mem[a + 3]; }
void WriteMacInt8(uint32 a, uint32 v) { mem[a] = (uint8)v; }
void WriteMacInt16(uint32 a, uint32 v) { mem[a] = (uint8)(v >> 8); mem[a + 1] = (uint8)v; }
void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, v >> 16); WriteMacInt16(a + 2, v & 0xffff); }
void *Mac_memset(uint32 a, int c, size_t n) { return memset(mem + a, c, n); }

enum {
	CUR_AP_NAME = 0x910,
	ENTRY = 0x3000,					// What SheepMem::ReserveProc gives
	TOC = 0x4000,					// The driver's data section
	PROBE_TOC = 0x6000,
	NEEDS = 0x8000, VIRT = 0x8400, USED = 0x8500, OUT = 0x8600,
	IMPORT = 0xa000,				// InputSprocket's routines: IMPORT + their number
	VIRTUAL_ELEMENT = 0x900000
};

// --- The emulator ---

static uint64 clock_us = 1000000;
static bool pref_gamepad = true;

uint64 GetTicks_usec(void) { return clock_us; }
bool PrefsFindBool(const char *name) { return !strcmp(name, "gamepad") && pref_gamepad; }
uint32 NativeOpcode(int selector) { return 0x18000000 | selector; }
uint32 SheepMem::ReserveProc(uint32) { return ENTRY; }

// --- The host's controllers ---

static PadState pad[MAX_PADS];
static PadInfo pad_info[MAX_PADS];
static std::vector<std::string> logged;

namespace gamepad {

const char VIRTUAL_NAME[] = "SheepRazor Test Gamepad";

void glog(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	logged.push_back(line);
}

bool host_supported(void) { return true; }
bool host_enabled(void) { return true; }
PadState host_read_pad(int slot) { return pad[slot]; }

bool host_pad_info(int slot, PadInfo &out)
{
	if (pad[slot].connected)
		out = pad_info[slot];
	return pad[slot].connected;
}

static uint32 probe_toc = 0;
uint32 probe_main(uint32 toc) { probe_toc = toc; return 0x777; }

}	// namespace gamepad

// The test pad as the host side gives it: the standard controls with a
// controller's own face names, and Misc 1 and Misc 2
static void plug_in(int slot, uint32 serial)
{
	memset(&pad[slot], 0, sizeof(pad[slot]));
	pad[slot].connected = true;
	pad[slot].serial = serial;
	PadInfo &p = pad_info[slot];
	p.name = VIRTUAL_NAME;
	for (int i = 0; i < S_COUNT; i++)
		p.control_names[i] = controls[i].name;
	p.control_names[S_SOUTH] = "A";
	p.control_names[S_EAST] = "B";
	p.control_names[S_WEST] = "X";
	p.control_names[S_NORTH] = "Y";
	p.has = standard_controls() | 1u << S_MISC1 | 1u << S_MISC2;
	p.permanent_id = permanent_id("ff00f5e1536865657052617a6f007601", slot);
	p.serial = serial;
}

// --- InputSprocket ---

static std::vector<std::string> asked;		// What it was asked, a line each
static uint8 device_def[DEVICE_DEF_SIZE];
static uint8 element_info[64][ELEMENT_INFO_SIZE];
static int devices_made = 0, elements_made = 0;
static bool reenter = false;				// Tickle the driver from inside the next push
static uint32 reentered = 0xffffffff;

static void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	asked.push_back(line);
}

static std::string hex_bytes(uint32 addr, uint32 n)
{
	std::string s;
	char b[4];
	for (uint32 i = 0; i < n; i++) {
		snprintf(b, sizeof(b), "%02x", mem[addr + i]);
		s += b;
	}
	return s;
}

static uint32 r12(uint32 call) { return GAMEPAD_STUB_LAYOUT << GAMEPAD_STUB_LAYOUT_SHIFT | call; }

// The calls that allocate or free in the guest, and the checks the driver
// made before them (GuestHeapCall), over the whole run
static int isp_heap_calls = 0, heap_checks = 0;

void GuestHeapCall(const char *, uint32)
{
	heap_checks++;
}

static uint32 isp(uint32 tvect, uint32 a1 = 0, uint32 a2 = 0, uint32 a3 = 0, uint32 a4 = 0)
{
	switch (tvect - IMPORT) {
	case ISP_DEVICE_NEW: case ISP_ELEMENT_NEW: case ISP_DEVICE_DISPOSE:
		isp_heap_calls++;
		break;
	}
	switch (tvect - IMPORT) {
	case ISP_GET_VERSION:
		say("GetVersion");
		WriteMacInt32(a1, 0x01738000);
		return a1;
	case ISP_DEVICE_NEW:
		say("DeviceNew \"%s\" %s %s id=%08x meta=%x refcon=%u", pstring(a1).c_str(), fourcc(ReadMacInt32(a1 + 64)).c_str(),
			fourcc(ReadMacInt32(a1 + 68)).c_str(), ReadMacInt32(a1 + 72), a2, a3);
		memcpy(device_def, mem + a1, DEVICE_DEF_SIZE);
		WriteMacInt32(a4, 0x20000 + 0x10000 * devices_made++);
		return 0;
	case ISP_DEVICE_GET_DEFINITION:
		say("DeviceGetDefinition %x %u", a1, a2);
		memcpy(mem + a3, device_def, DEVICE_DEF_SIZE);
		return 0;
	case ISP_ELEMENT_NEW: {
		say("ElementNew dev=%x group=%u \"%s\" %s %s cfg=%s data=%u", ReadMacInt32(a1), ReadMacInt32(a1 + 4),
			pstring(a1 + 8).c_str(), fourcc(ReadMacInt32(a1 + 72)).c_str(), fourcc(ReadMacInt32(a1 + 76)).c_str(),
			hex_bytes(ReadMacInt32(a1 + 80), ReadMacInt32(a1 + 84)).c_str(), ReadMacInt32(a1 + 88));
		uint8 *info = element_info[elements_made % 64];
		memset(info, 0, ELEMENT_INFO_SIZE);
		memcpy(info, mem + a1 + 76, 4);				// label
		memcpy(info + 4, mem + a1 + 72, 4);			// kind
		memcpy(info + 8, mem + a1 + 8, 64);			// name
		WriteMacInt32(a2, 0x40000 + 0x10000 * elements_made++);
		return 0;
	}
	case ISP_ELEMENT_GET_INFO:
		say("ElementGetInfo %x", a1);
		memcpy(mem + a2, element_info[((a1 - 0x40000) >> 16) % 64], ELEMENT_INFO_SIZE);
		return 0;
	case ISP_UPTIME:
		say("Uptime");
		WriteMacInt32(a1, 0);
		WriteMacInt32(a1 + 4, (uint32)clock_us);
		return a1;
	case ISP_ELEMENT_PUSH_SIMPLE_DATA:
		say("Push %x %08x", a1, a2);
		if (reenter) {
			reenter = false;
			const uint32 none[8] = {0};
			reentered = GamepadDispatch(r12(GAMEPAD_TICKLE), TOC, none, 0);
		}
		return 0;
	case ISP_ELEMENT_PUSH_COMPLEX_DATA:
		say("PushComplex %x %u x=%08x y=%08x dir=%u", a1, a2, ReadMacInt32(a3), ReadMacInt32(a3 + 4), ReadMacInt32(a3 + 8));
		return 0;
	case ISP_ELEMENT_DISPOSE:
		say("ElementDispose %x", a1);
		return 0;
	case ISP_DEVICE_DISPOSE:
		say("DeviceDispose %x", a1);
		return 0;
	default:
		say("? %x", tvect);
		return 0;
	}
}

uint32 call_macos(uint32 tvect) { return isp(tvect); }
uint32 call_macos1(uint32 tvect, uint32 a1) { return isp(tvect, a1); }
uint32 call_macos2(uint32 tvect, uint32 a1, uint32 a2) { return isp(tvect, a1, a2); }
uint32 call_macos3(uint32 tvect, uint32 a1, uint32 a2, uint32 a3) { return isp(tvect, a1, a2, a3); }
uint32 call_macos4(uint32 tvect, uint32 a1, uint32 a2, uint32 a3, uint32 a4) { return isp(tvect, a1, a2, a3, a4); }

// --- The test ---

static int failures = 0, checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	}
}

// The driver, called as a stub calls it; what InputSprocket was asked meanwhile is left in asked
static uint32 driver(uint32 call, uint32 a0 = 0, uint32 a1 = 0, uint32 a2 = 0, uint32 a3 = 0, uint32 a4 = 0,
	uint32 a5 = 0, uint32 a6 = 0)
{
	const uint32 args[8] = {a0, a1, a2, a3, a4, a5, a6, 0};
	asked.clear();
	return GamepadDispatch(r12(call), TOC, args, 0);
}

static uint32 selector(int sel, uint32 a0 = 0, uint32 a1 = 0, uint32 a2 = 0, uint32 a3 = 0, uint32 a4 = 0,
	uint32 a5 = 0, uint32 a6 = 0)
{
	return driver(GAMEPAD_SELECTOR_1 + sel - 1, a0, a1, a2, a3, a4, a5, a6);
}

static void check_asked(const char *const *want, size_t count, const char *what)
{
	bool ok = asked.size() == count;
	for (size_t i = 0; ok && i < count; i++)
		ok = asked[i] == want[i];
	check(ok, what);
	if (!ok) {
		for (size_t i = 0; i < asked.size() || i < count; i++)
			printf("      %c got  %s\n      %c want %s\n", i < asked.size() && i < count && asked[i] == want[i] ? ' ' : '!',
				i < asked.size() ? asked[i].c_str() : "(nothing)", ' ', i < count ? want[i] : "(nothing)");
	}
}
#define CHECK_ASKED(want, what) check_asked(want, sizeof(want) / sizeof(want[0]), what)

static void check_nothing_asked(const char *what)
{
	check_asked(NULL, 0, what);
}

static bool was_logged(const char *text)
{
	for (size_t i = 0; i < logged.size(); i++)
		if (logged[i].find(text) != std::string::npos)
			return true;
	return false;
}

static void set_up(void)
{
	write_pstring(CUR_AP_NAME, "Test Program", 31);
	for (int i = 0; i < GAMEPAD_IMPORT_COUNT; i++)
		WriteMacInt32(TOC + GAMEPAD_DATA_IMPORTS + 4 * i, IMPORT + i);
	WriteMacInt32(TOC + GAMEPAD_DATA_STUB_HEADER, GAMEPAD_STUB_MAGIC);
	WriteMacInt32(TOC + GAMEPAD_DATA_STUB_HEADER + 4, GAMEPAD_STUB_LAYOUT);
	WriteMacInt32(PROBE_TOC + GAMEPAD_PROBE_STUB_HEADER, GAMEPAD_STUB_MAGIC);
	WriteMacInt32(PROBE_TOC + GAMEPAD_PROBE_STUB_HEADER + 4, GAMEPAD_STUB_LAYOUT);
}

static void test_entry_and_stubs(void)
{
	pref_gamepad = false;
	check(GamepadEntry() == 0, "no entry with the gamepad pref off");
	pref_gamepad = true;
	check(GamepadEntry() == ENTRY && ReadMacInt32(ENTRY) == NativeOpcode(NATIVE_GAMEPAD), "the entry holds the gamepad opcode");

	const uint32 none[8] = {0};
	asked.clear();
	check(GamepadDispatch(GAMEPAD_INIT, TOC, none, 0) == (uint32)PARAM_ERR, "a driver from before layouts gets paramErr");
	check(GamepadDispatch(2 << GAMEPAD_STUB_LAYOUT_SHIFT | GAMEPAD_TICKLE, TOC, none, 0) == (uint32)PARAM_ERR,
		"a driver of a later layout gets paramErr");
	WriteMacInt32(TOC + GAMEPAD_DATA_STUB_HEADER + 4, 7);
	check(GamepadDispatch(r12(GAMEPAD_INIT), TOC, none, 0) == (uint32)PARAM_ERR, "a driver whose header disagrees gets paramErr");
	WriteMacInt32(TOC + GAMEPAD_DATA_STUB_HEADER + 4, GAMEPAD_STUB_LAYOUT);
	check_nothing_asked("a refused stub makes no call into the guest");
	check(was_logged("refused the driver (call 0): its stub layout is 0; this build takes layout 1") &&
		was_logged("refused the driver (call 5): its stub layout is 2;") &&
		was_logged("its stub layout is 1 but its header reads 53526770 00000007;"), "each refusal is in the log");
	check(GamepadDispatch(r12(GAMEPAD_CALL_COUNT), TOC, none, 0) == (uint32)PARAM_ERR, "a call past the last gets paramErr");

	check(GamepadDispatch(r12(GAMEPAD_PROBE_MAIN), PROBE_TOC, none, 0) == 0x777 && probe_toc == PROBE_TOC,
		"the probe's stub reaches the probe");
	check(GamepadDispatch(GAMEPAD_PROBE_MAIN, PROBE_TOC, none, 0) == (uint32)PARAM_ERR, "a probe from before layouts gets paramErr");
}

static void test_load(void)
{
	check(driver(GAMEPAD_INIT) == 0, "the fragment's initialisation");
	check_nothing_asked("initialisation asks InputSprocket nothing");
	WriteMacInt8(OUT, 0);
	check(driver(GAMEPAD_CHECK_CONFIGURATION, OUT) == 0 && ReadMacInt8(OUT) == 1, "CheckConfiguration says valid");

	// As GAMEPAD_LOG and the probe's list of elements showed the real driver's
	// device: 6 axes, the pad, 11 buttons, Misc 1 and Misc 2; five read back
	static const char *const want[] = {
		"GetVersion",
		"DeviceNew \"SheepRazor Test Gamepad\" gmpd SRgp id=6da5842d meta=4060 refcon=0",
		"DeviceGetDefinition 20000 92",
		"ElementNew dev=20000 group=1 \"Left Stick X\" axis xaxi cfg=01 data=4",
		"ElementGetInfo 40000",
		"ElementNew dev=20000 group=1 \"Left Stick Y\" axis yaxi cfg=01 data=4",
		"ElementNew dev=20000 group=2 \"Right Stick X\" axis rxax cfg=01 data=4",
		"ElementNew dev=20000 group=2 \"Right Stick Y\" axis ryax cfg=01 data=4",
		"ElementNew dev=20000 group=0 \"Left Trigger\" axis zaxi cfg=00 data=4",
		"ElementNew dev=20000 group=0 \"Right Trigger\" axis rzax cfg=00 data=4",
		"ElementNew dev=20000 group=0 \"D-Pad\" dpad povh cfg=0000000000000000 data=4",
		"ElementGetInfo a0000",
		"ElementNew dev=20000 group=0 \"A\" butn fire cfg=00000000 data=4",
		"ElementGetInfo b0000",
		"ElementNew dev=20000 group=0 \"B\" butn none cfg=00000001 data=4",
		"ElementNew dev=20000 group=0 \"X\" butn none cfg=00000002 data=4",
		"ElementNew dev=20000 group=0 \"Y\" butn none cfg=00000003 data=4",
		"ElementNew dev=20000 group=0 \"Left Shoulder\" butn none cfg=00000004 data=4",
		"ElementNew dev=20000 group=0 \"Right Shoulder\" butn none cfg=00000005 data=4",
		"ElementNew dev=20000 group=0 \"Left Stick Button\" butn none cfg=00000006 data=4",
		"ElementNew dev=20000 group=0 \"Right Stick Button\" butn none cfg=00000007 data=4",
		"ElementNew dev=20000 group=0 \"Start\" butn paus cfg=00000008 data=4",
		"ElementNew dev=20000 group=0 \"Back\" butn optn cfg=00000009 data=4",
		"ElementNew dev=20000 group=0 \"Guide\" butn none cfg=0000000a data=4",
		"ElementNew dev=20000 group=0 \"Misc 1\" butn none cfg=0000000b data=4",
		"ElementGetInfo 160000",
		"ElementNew dev=20000 group=0 \"Misc 2\" butn none cfg=0000000c data=4",
		"ElementGetInfo 170000",
	};
	plug_in(0, 1);
	WriteMacInt8(OUT, 0);
	logged.clear();
	check(driver(GAMEPAD_FIND_AND_LOAD_DEVICES, OUT) == 0 && ReadMacInt8(OUT) == 1, "FindAndLoadDevices keeps the driver loaded");
	CHECK_ASKED(want, "the device and its 20 elements, as InputSprocket is asked for them");
	check(was_logged("read back (0): \"SheepRazor Test Gamepad\" class gmpd identifier SRgp id 0x6da5842d") &&
		was_logged("element 0x160000 read back (0): label none kind butn \"Misc 1\"") &&
		was_logged("ISp version 01738000, program \"Test Program\""), "the log's lines for the device");

	check(driver(GAMEPAD_METAHANDLER, 0, 1) == TOC + GAMEPAD_DATA_TVECTS + 8 * (GAMEPAD_SELECTOR_1 - 2) &&
		driver(GAMEPAD_METAHANDLER, 0, 18) == TOC + GAMEPAD_DATA_TVECTS + 8 * (GAMEPAD_SELECTOR_1 + 17 - 2) &&
		driver(GAMEPAD_METAHANDLER, 0, 0) == 0 && driver(GAMEPAD_METAHANDLER, 0, 19) == 0,
		"the metahandler gives selectors 1 to 18 their routines");
}

static void write_need(int i, const char *name, uint32 kind, uint32 label, uint32 flags = 0)
{
	const uint32 n = NEEDS + NEED_SIZE * i;
	Mac_memset(n, 0, NEED_SIZE);
	write_pstring(n, name, 63);
	WriteMacInt32(n + 68, kind);
	WriteMacInt32(n + 72, label);
	WriteMacInt32(n + 76, flags);
	WriteMacInt32(VIRT + 4 * i, VIRTUAL_ELEMENT + i);
	WriteMacInt8(USED + i, 0);
}

static void tick(void)
{
	clock_us += 500000;
	selector(15, 0);
}

static void test_needs_and_values(void)
{
	// The probe's needs, and one for the keyboard that the driver leaves alone
	write_need(0, "Turn", KIND_AXIS, four('x','a','x','i'));
	write_need(1, "Move", KIND_AXIS, four('y','a','x','i'));
	write_need(2, "Fire", KIND_BUTTON, four('f','i','r','e'));
	write_need(3, "Jump", KIND_BUTTON, four('n','o','n','e'));
	write_need(4, "Look", KIND_DPAD, four('p','o','v','h'));
	write_need(5, "Quit", KIND_BUTTON, four('q','u','i','t'), NEED_UTILITY);
	logged.clear();
	check(selector(1, 0, 6, NEEDS, VIRT, USED, four('S','R','p','b'), four('S','R','p','b')) == 0, "Init");
	check_nothing_asked("Init asks InputSprocket nothing");
	check(hex_bytes(USED, 6) == "010101010100", "Init marks the needs it serves as used");
	check(was_logged("need 2 \"Fire\" kind butn label fire player 0 group 0 flags 0 -> South Button") &&
		was_logged("need 3 \"Jump\" kind butn label none player 0 group 0 flags 0 -> East Button") &&
		was_logged("need 5 \"Quit\" kind butn label quit player 0 group 0 flags 0x2 -> -"), "the log's lines for the needs");
	check(selector(1, 3, 6, NEEDS, VIRT, USED) == (uint32)PARAM_ERR, "Init for a slot with no device gets paramErr");

	static const char *const first[] = {
		"Uptime",
		"Push 40000 7fffffff", "Push 50000 7fffffff", "Push 60000 7fffffff", "Push 70000 7fffffff",
		"Push 80000 00000000", "Push 90000 00000000", "Push a0000 00000000",
		"Push b0000 00000000", "Push c0000 00000000", "Push d0000 00000000", "Push e0000 00000000",
		"Push f0000 00000000", "Push 100000 00000000", "Push 110000 00000000", "Push 120000 00000000",
		"Push 130000 00000000", "Push 140000 00000000", "Push 150000 00000000", "Push 160000 00000000",
		"Push 170000 00000000",
		"Push 900000 7fffffff", "Push 900001 7fffffff", "Push 900002 00000000", "Push 900003 00000000",
		"Push 900004 00000000",
	};
	tick();
	CHECK_ASKED(first, "the first tick pushes every element and every need, after asking the time once");
	tick();
	check_nothing_asked("a tick with nothing changed pushes nothing");

	static const char *const moved[] = {
		"Uptime", "Push 40000 ffffffff", "Push c0000 00000001", "Push 900000 ffffffff", "Push 900003 00000001",
	};
	pad[0].axis[AXIS_LEFT_X] = 32767;
	pad[0].buttons = 1u << BUTTON_EAST;
	reenter = true;
	tick();
	CHECK_ASKED(moved, "a stick and a button moved: their elements and their needs");
	check(reentered == 0, "a tickle that finds the driver busy returns at once, and pushes nothing");

	static const char *const inactive[] = { "Uptime", "Push b0000 00000001" };
	check(selector(13, 0, 0) == 0, "SetActive off");
	pad[0].buttons |= 1u << BUTTON_SOUTH;
	tick();
	CHECK_ASKED(inactive, "an inactive device pushes its own elements only");
	static const char *const active[] = { "Uptime", "Push 900002 00000001" };
	check(selector(13, 0, 1) == 0, "SetActive on");
	tick();
	CHECK_ASKED(active, "active again, the need catches up");

	// Movement and delta needs: the left stick as ISp's movement data, the
	// right stick's deflection as movement per tick (half a second here)
	write_need(0, "Walk", KIND_MOVEMENT, four('m','o','v','e'));
	write_need(1, "Look", KIND_DELTA, four('x','d','l','t'));
	write_need(2, "Shoot", KIND_BUTTON, four('n','o','n','e'), NEED_NO_MULTI_CONFIG);
	WriteMacInt8(USED + 2, 1);			// Another device took it
	check(selector(1, 0, 3, NEEDS, VIRT, USED) == 0 && hex_bytes(USED, 3) == "010101", "Init again, with other needs");
	static const char *const complex_needs[] = {
		"Uptime", "Push 60000 ffffffff", "PushComplex 900000 12 x=ffffffff y=7fffffff dir=5", "Push 900001 00040000",
	};
	pad[0].axis[AXIS_RIGHT_X] = 32767;
	tick();
	CHECK_ASKED(complex_needs, "movement data and a delta; the need another device took is left alone");
	static const char *const delta_again[] = { "Uptime", "Push 900001 00040000" };
	tick();
	CHECK_ASKED(delta_again, "a delta is pushed every tick the stick is held; movement only when it changes");

	check(selector(2, 0) == 0, "Stop");
	tick();
	check_nothing_asked("after Stop no need is pushed");
}

static void test_other_selectors(void)
{
	WriteMacInt32(OUT, 0x11111111);
	WriteMacInt32(OUT + 4, 0x22222222);
	check(selector(3, 0, OUT, OUT + 4) == 0 && ReadMacInt32(OUT) == 0 && ReadMacInt32(OUT + 4) == 0, "GetSize: no panel");
	WriteMacInt8(OUT, 9);
	check(selector(4, 0, 0, OUT) == 0 && ReadMacInt8(OUT) == 0, "HandleEvent: not handled");
	check(selector(9, 0, OUT) == (uint32)PARAM_ERR, "GetIcon: paramErr");
	WriteMacInt32(OUT, 0x33333333);
	check(selector(10, 0, 100, OUT + 8, OUT) == 0 && ReadMacInt32(OUT) == 0, "GetState: nothing kept");
	WriteMacInt8(OUT, 9);
	check(selector(12, 0, OUT) == 0 && ReadMacInt8(OUT) == 0, "Dirty: no");
	check(selector(18, 0, OUT) == 0 && selector(5, 0) == 0 && selector(11, 0, OUT, 4) == 0 && selector(17, 0) == 0,
		"Click, Show, SetState and Draw do nothing");
	check_nothing_asked("none of them asks InputSprocket anything");
}

static size_t count_asked(const char *prefix)
{
	size_t n = 0;
	for (size_t i = 0; i < asked.size(); i++)
		n += asked[i].compare(0, strlen(prefix), prefix) == 0;
	return n;
}

static void test_unplug(void)
{
	// Held controls are let go when the controller leaves, by the device's
	// own Tickle; the driver's Tickle then disposes of the device
	static const char *const let_go[] = {
		"Uptime", "Push 40000 7fffffff", "Push 60000 7fffffff", "Push b0000 00000000", "Push c0000 00000000",
	};
	pad[0].connected = false;
	logged.clear();
	tick();
	CHECK_ASKED(let_go, "an unplugged controller's controls are let go");
	check(was_logged("slot 0's controller went away; its controls let go"), "and the log says so");
	tick();
	check_nothing_asked("once");

	check(driver(GAMEPAD_TICKLE) == 0, "the driver's Tickle");
	check(asked.size() == 21 && count_asked("ElementDispose ") == 20 && asked[0] == "ElementDispose 40000" &&
		asked[20] == "DeviceDispose 20000", "disposes of the 20 elements, then the device");

	plug_in(0, 2);
	check(driver(GAMEPAD_TICKLE) == 0, "the driver's Tickle after plugging in again");
	check(count_asked("DeviceNew ") == 1 && count_asked("ElementNew ") == 20 && count_asked("Push ") == 20,
		"makes the device again and pushes its elements");
	plug_in(1, 3);
	driver(GAMEPAD_TICKLE);
	check(count_asked("DeviceNew \"SheepRazor Test Gamepad\" gmpd SRgp id=6da5842c meta=4060 refcon=1") == 1 &&
		count_asked("ElementNew ") == 20, "a second controller gets a device of its own, for slot 1");

	check(driver(GAMEPAD_DISPOSE_DEVICES) == 0 && count_asked("ElementDispose ") == 40 && count_asked("DeviceDispose ") == 2,
		"DisposeDevices disposes of both");
	driver(GAMEPAD_TICKLE);
	check_nothing_asked("and the driver's Tickle makes none until FindAndLoadDevices is called again");
	check(driver(GAMEPAD_TERM) == 0, "the fragment's termination");
}

int main()
{
	set_up();
	test_entry_and_stubs();
	test_load();
	test_needs_and_values();
	test_other_selectors();
	test_unplug();
	check(isp_heap_calls > 0 && heap_checks == isp_heap_calls,
		"each ISpDevice_New, ISpElement_New and ISpDevice_Dispose comes after the interrupt-time check");
	printf("%s, %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
	return failures ? 1 : 0;
}
