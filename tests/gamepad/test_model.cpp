/*
 *  test_model.cpp - The gamepad driver's rules, without SDL or a guest
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  The values expected here are those the driver gave before its rules
 *  were moved into gamepad_model.cpp: from the code as it was, and from the
 *  log of a scripted Gamepad Probe run (the permanent ID, the needs' controls).
 */

#include "gamepad_model.h"

#include <stdio.h>
#include <string.h>

using namespace gamepad;

static int failures = 0, checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL  %s\n", what);
	}
}

static void check_u(uint32_t got, uint32_t want, const char *what)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: got %#x, want %#x\n", what, got, want);
	}
}

static void check_s(const std::string &got, const char *want, const char *what)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL  %s: got \"%s\", want \"%s\"\n", what, got.c_str(), want);
	}
}

static PadState rest(void)
{
	PadState s;
	memset(&s, 0, sizeof(s));
	s.connected = true;
	return s;
}

static void test_controls(void)
{
	check(S_STANDARD == 18 && S_COUNT == 29, "18 standard controls, 29 in all");
	int axes = 0, pads = 0, buttons = 0;
	for (int i = 0; i < S_COUNT; i++) {
		check(controls[i].source == i, "the table is in Source order");
		axes += controls[i].kind == KIND_AXIS;
		pads += controls[i].kind == KIND_DPAD;
		buttons += controls[i].kind == KIND_BUTTON;
	}
	check(axes == 6 && pads == 1 && buttons == 22, "six axes, a pad and 22 buttons");
	check_s(fourcc(controls[S_LEFT_X].label), "xaxi", "left stick x's label");
	check_s(fourcc(controls[S_LEFT_TRIGGER].label), "zaxi", "left trigger's label");
	check_s(fourcc(controls[S_RIGHT_TRIGGER].label), "rzax", "right trigger's label");
	check_s(fourcc(controls[S_DPAD].label), "povh", "the pad's label");
	check_s(fourcc(controls[S_SOUTH].label), "fire", "south's label");
	check_s(fourcc(controls[S_START].label), "paus", "start's label");
	check_s(fourcc(controls[S_BACK].label), "optn", "back's label");
	check_s(fourcc(controls[S_GUIDE].label), "none", "guide's label");
	check(controls[S_LEFT_X].group == 1 && controls[S_LEFT_Y].group == 1 && controls[S_RIGHT_X].group == 2 &&
		controls[S_RIGHT_Y].group == 2 && controls[S_LEFT_TRIGGER].group == 0, "the sticks are groups 1 and 2");
	check(controls[S_RIGHT_TRIGGER].host == 5 && controls[S_DPAD].host == -1 && controls[S_SOUTH].host == 0 &&
		controls[S_START].host == 6 && controls[S_BACK].host == 4 && controls[S_LEFT_SHOULDER].host == 9 &&
		controls[S_MISC1].host == 15 && controls[S_TOUCHPAD].host == 20 && controls[S_MISC2].host == 21 &&
		controls[S_MISC6].host == 25, "host axes and buttons in SDL 3's numbering");
	check_s(controls[S_MISC1].name, "Misc 1", "the first extra button");
	check(BUTTON_DPAD_UP == 11 && BUTTON_DPAD_RIGHT == 14 && BUTTON_COUNT == 26 && AXIS_COUNT == 6, "SDL 3's counts");

	check_u(standard_controls(), 0x3ffff, "the standard controls' mask");
	check_s(extras_text(standard_controls()), "", "no extras");
	check_s(extras_text(standard_controls() | 1u << S_MISC1 | 1u << S_MISC2), ", with Misc 1, Misc 2", "the test pad's extras");

	// The elements of the test pad's device: what ISpElement_New is told
	int n = 0;
	static const uint32_t want_len[20] = {1, 1, 1, 1, 1, 1, 8, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};
	static const uint32_t want_val[20] = {1, 1, 1, 1, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	const uint32_t has = standard_controls() | 1u << S_MISC1 | 1u << S_MISC2;
	int k = 0;
	for (int i = 0; i < S_COUNT; i++) {
		if (!((has >> i) & 1))
			continue;
		const ElementConfig c = element_config((Source)i, n);
		check(k < 20 && c.length == want_len[k] && c.value == want_val[k], "an element's configuration info");
		k++;
	}
	check(k == 20 && n == 13, "20 elements, 13 of them buttons");
	check(element_read_back(S_LEFT_X) && element_read_back(S_DPAD) && element_read_back(S_SOUTH) &&
		element_read_back(S_MISC1) && element_read_back(S_MISC6) && !element_read_back(S_LEFT_Y) &&
		!element_read_back(S_EAST) && !element_read_back(S_GUIDE), "which elements are read back");
}

static void test_values(void)
{
	check_u(stick_value(0), AXIS_MIDDLE, "stick at rest");
	check_u(stick_value(2999), AXIS_MIDDLE, "stick inside the dead zone");
	check_u(stick_value(-2999), AXIS_MIDDLE, "stick inside the dead zone, the other way");
	check_u(stick_value(3000), 0x8bb88bb8, "stick at the dead zone's edge");
	check_u(stick_value(-3000), 0x74487448, "stick at the dead zone's other edge");
	check_u(stick_value(32767), 0xffffffff, "stick full right");
	check_u(stick_value(-32768), 0, "stick full left");
	check_u(trigger_value(0), 0, "trigger at rest");
	check_u(trigger_value(-100), 0, "trigger below rest");
	check_u(trigger_value(32767), 0xffffffff, "trigger full");
	check_u(trigger_value(16384), 0x80010001, "trigger just past half");
	check_u(trigger_value(16383), 0x7ffefffd, "trigger just under half");

	static const uint8_t want[16] = {		// Bits: up, down, left, right
		PAD_IDLE, PAD_UP, PAD_DOWN, PAD_IDLE, PAD_LEFT, PAD_UP_LEFT, PAD_DOWN_LEFT, PAD_LEFT,
		PAD_RIGHT, PAD_UP_RIGHT, PAD_DOWN_RIGHT, PAD_RIGHT, PAD_IDLE, PAD_UP, PAD_DOWN, PAD_IDLE
	};
	for (uint32_t m = 0; m < 16; m++)
		check_u(dpad_value(m << BUTTON_DPAD_UP), want[m], "a pad direction");
	check(PAD_IDLE == 0 && PAD_LEFT == 1 && PAD_UP == 3 && PAD_RIGHT == 5 && PAD_DOWN == 7 && PAD_DOWN_LEFT == 8,
		"ISp's pad directions");
	check_u(dpad_value(0xffffffff & ~(15u << BUTTON_DPAD_UP)), PAD_IDLE, "other buttons do not move the pad");

	PadState s = rest();
	s.axis[AXIS_LEFT_X] = 32767;
	s.axis[AXIS_RIGHT_Y] = -32768;
	s.axis[AXIS_RIGHT_TRIGGER] = 32767;
	s.buttons = 1u << BUTTON_EAST | 1u << BUTTON_DPAD_UP | 1u << BUTTON_MISC2 | 1u << BUTTON_START;
	static const uint32_t values[S_COUNT] = {
		0xffffffff, AXIS_MIDDLE, AXIS_MIDDLE, 0, 0, 0xffffffff, PAD_UP,
		0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0,
		0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0
	};
	for (int i = 0; i < S_COUNT; i++)
		check_u(control_value(s, (Source)i), values[i], controls[i].name);
}

static bool same(const Choice &c, Source s, Mode m, int arg)
{
	return c.source == s && c.mode == m && c.arg == arg;
}

// The controls given to a list of needs of one kind and label, until none is left
static std::vector<Choice> take_all(uint32_t kind, uint32_t label)
{
	std::vector<Choice> taken;
	Choice c;
	while (taken.size() < 64 && choose(taken, kind, label, c))
		taken.push_back(c);
	return taken;
}

static void test_needs(void)
{
	// The probe's five needs, as its log shows them served
	static const struct { uint32_t kind, label; Source want; } probe[5] = {
		{KIND_AXIS, four('x','a','x','i'), S_LEFT_X}, {KIND_AXIS, four('y','a','x','i'), S_LEFT_Y},
		{KIND_BUTTON, four('f','i','r','e'), S_SOUTH}, {KIND_BUTTON, four('n','o','n','e'), S_EAST},
		{KIND_DPAD, four('p','o','v','h'), S_DPAD},
	};
	std::vector<Choice> taken;
	for (int i = 0; i < 5; i++) {
		Choice c;
		check(choose(taken, probe[i].kind, probe[i].label, c) && same(c, probe[i].want, M_SAME, 0), "a probe need");
		taken.push_back(c);
	}

	// Every button need in turn: by order once South is gone, the triggers
	// and the pad's directions as buttons, Start and Back last
	const std::vector<Choice> b = take_all(KIND_BUTTON, four('n','o','n','e'));
	static const struct { Source s; Mode m; int arg; } buttons[16] = {
		{S_SOUTH, M_SAME, 0}, {S_EAST, M_SAME, 0}, {S_WEST, M_SAME, 0}, {S_NORTH, M_SAME, 0},
		{S_RIGHT_SHOULDER, M_SAME, 0}, {S_LEFT_SHOULDER, M_SAME, 0},
		{S_RIGHT_TRIGGER, M_TRIGGER_AS_BUTTON, 0}, {S_LEFT_TRIGGER, M_TRIGGER_AS_BUTTON, 0},
		{S_RIGHT_STICK, M_SAME, 0}, {S_LEFT_STICK, M_SAME, 0},
		{S_DPAD, M_PAD_AS_BUTTON, 0}, {S_DPAD, M_PAD_AS_BUTTON, 1}, {S_DPAD, M_PAD_AS_BUTTON, 2}, {S_DPAD, M_PAD_AS_BUTTON, 3},
		{S_START, M_SAME, 0}, {S_BACK, M_SAME, 0},
	};
	check(b.size() == 16, "16 controls serve button needs");
	for (size_t i = 0; i < b.size() && i < 16; i++)
		check(same(b[i], buttons[i].s, buttons[i].m, buttons[i].arg), "a button need, by order");

	const std::vector<Choice> fire = take_all(KIND_BUTTON, four('f','i','r','e'));
	check(fire.size() == 16 && same(fire[0], S_SOUTH, M_SAME, 0) && same(fire[1], S_EAST, M_SAME, 0),
		"a second fire need gets the next button");
	const std::vector<Choice> pause = take_all(KIND_BUTTON, four('p','a','u','s'));
	check(pause.size() == 16 && same(pause[0], S_START, M_SAME, 0) && same(pause[1], S_SOUTH, M_SAME, 0) &&
		same(pause[15], S_BACK, M_SAME, 0), "a pause need gets Start first");
	const std::vector<Choice> start = take_all(KIND_BUTTON, four('s','t','r','t'));
	check(start.size() == 16 && same(start[0], S_BACK, M_SAME, 0), "a start need gets Back");

	const std::vector<Choice> axes = take_all(KIND_AXIS, four('n','o','n','e'));
	static const Source axis_order[6] = {S_LEFT_X, S_LEFT_Y, S_RIGHT_X, S_RIGHT_Y, S_RIGHT_TRIGGER, S_LEFT_TRIGGER};
	check(axes.size() == 6, "six controls serve axis needs");
	for (size_t i = 0; i < axes.size() && i < 6; i++)
		check(same(axes[i], axis_order[i], M_SAME, 0), "an axis need, by order");
	static const struct { const char *label; Source want; } axis_label[7] = {
		{"zaxi", S_RIGHT_X}, {"rxax", S_RIGHT_X}, {"ryax", S_RIGHT_Y}, {"rzax", S_RIGHT_X},
		{"thrt", S_RIGHT_TRIGGER}, {"gasp", S_RIGHT_TRIGGER}, {"brak", S_LEFT_TRIGGER},
	};
	for (int i = 0; i < 7; i++) {
		const char *l = axis_label[i].label;
		Choice c;
		check(choose(std::vector<Choice>(), KIND_AXIS, four(l[0], l[1], l[2], l[3]), c) &&
			same(c, axis_label[i].want, M_SAME, 0), l);
	}

	const std::vector<Choice> deltas = take_all(KIND_DELTA, four('x','d','l','t'));
	check(deltas.size() == 4 && same(deltas[0], S_RIGHT_X, M_STICK_AS_DELTA, 0) &&
		same(deltas[1], S_RIGHT_Y, M_STICK_AS_DELTA, 0) && same(deltas[2], S_LEFT_X, M_STICK_AS_DELTA, 0) &&
		same(deltas[3], S_LEFT_Y, M_STICK_AS_DELTA, 0), "delta needs: the right stick, then the left");
	Choice c;
	check(choose(std::vector<Choice>(), KIND_DELTA, four('y','d','l','t'), c) && same(c, S_RIGHT_Y, M_STICK_AS_DELTA, 0),
		"a y delta need");
	check(take_all(KIND_DPAD, 0).size() == 1 && take_all(KIND_MOVEMENT, 0).size() == 1, "one pad and one movement");
	check(choose(std::vector<Choice>(), KIND_MOVEMENT, four('m','o','v','e'), c) && same(c, S_LEFT_X, M_STICK_AS_MOVEMENT, 0),
		"a movement need gets the left stick");
	check(!choose(std::vector<Choice>(), four('k','e','y','b'), 0, c), "a kind the pad has nothing for");

	check(need_wanted(0, false) && need_wanted(0, true) && need_wanted(NEED_NO_MULTI_CONFIG, false) &&
		!need_wanted(NEED_NO_MULTI_CONFIG, true) && !need_wanted(NEED_UTILITY, false) &&
		!need_wanted(NEED_NO_AUTO_CONFIG, false) && need_wanted(1 << 2 | 1 << 3 | 1 << 5, true),
		"which needs the driver serves, by their flags");

	check_s(mode_name(M_SAME), "", "mode name");
	check_s(mode_name(M_TRIGGER_AS_BUTTON), " as button", "mode name");
	check_s(mode_name(M_PAD_AS_BUTTON), " direction as button", "mode name");
	check_s(mode_name(M_STICK_AS_DELTA), " as delta", "mode name");
	check_s(mode_name(M_STICK_AS_MOVEMENT), " as movement", "mode name");
}

static void test_need_values(void)
{
	check(trigger_as_button(0x80000000) == 1 && trigger_as_button(0x7fffffff) == 0 && trigger_as_button(0xffffffff) == 1 &&
		trigger_as_button(0) == 0, "a trigger is a button down past half way");
	const uint32_t up_right = 1u << BUTTON_DPAD_UP | 1u << BUTTON_DPAD_RIGHT;
	check(pad_as_button(up_right, 0) == 1 && pad_as_button(up_right, 1) == 0 && pad_as_button(up_right, 2) == 0 &&
		pad_as_button(up_right, 3) == 1, "the pad's directions as buttons");

	uint32_t v = 0x12345678;
	check(!stick_as_delta(AXIS_MIDDLE, 0.25, v) && v == 0x12345678, "a resting stick moves nothing");
	check(!stick_as_delta(0xffffffff, 0, v), "no time, no movement");
	check(stick_as_delta(0xffffffff, 0.5, v), "a full stick moves");
	check_u(v, 0x40000, "full right for half a second: 4.0 in 16.16");
	check(stick_as_delta(0, 0.5, v), "a full stick moves the other way");
	check_u(v, 0xfffc0000, "full left for half a second: -4.0");
	check(stick_as_delta(0xffffffff, 1e-9, v) && v == 0, "a movement too small for 16.16 is still pushed, as 0");

	PadState s = rest();
	Movement m = stick_as_movement(s);
	check(m.x == AXIS_MIDDLE && m.y == AXIS_MIDDLE && m.direction == PAD_IDLE, "movement at rest");
	check_u(m.key, AXIS_MIDDLE ^ (AXIS_MIDDLE * 31u), "movement's key at rest");
	s.axis[AXIS_LEFT_X] = 32767;
	s.axis[AXIS_LEFT_Y] = -32768;
	m = stick_as_movement(s);
	check(m.x == 0xffffffff && m.y == 0 && m.direction == PAD_UP_RIGHT, "movement up and right");
	check_u(m.key, 0xffffffff ^ ((uint32_t)PAD_UP_RIGHT << 28), "movement's key up and right");
	s.axis[AXIS_LEFT_X] = 16000;			// 0xbe80be80: not far enough for a direction
	s.axis[AXIS_LEFT_Y] = 17000;			// 0xc268c268: far enough
	m = stick_as_movement(s);
	check(m.direction == PAD_DOWN, "movement's direction starts three quarters of the way out");
}

static void test_selectors(void)
{
	check_s(selector_name(1), "Init", "selector 1");
	check_s(selector_name(13), "SetActive", "selector 13");
	check_s(selector_name(15), "Tickle", "selector 15");
	check_s(selector_name(16), "InterruptTickle", "selector 16");
	check_s(selector_name(18), "Click", "selector 18");
	check_s(selector_name(19), "ADBReInit (not offered)", "selector 19");
	check_s(selector_name(22), "CalibrateDialog (not offered)", "selector 22");
	check_s(selector_name(0), "?", "selector 0");
	check_s(selector_name(23), "?", "selector 23");
	check_s(selector_name(-1), "?", "selector -1");
}

static GamepadIdentity ident(char backend, uint16_t vendor, const char *name)
{
	GamepadIdentity p;
	p.backend = backend;
	p.vendor = vendor;
	p.product = 1;
	p.name = name;
	return p;
}

static void test_slots(void)
{
	check_u(crc32("123456789", 9), 0xcbf43926, "CRC-32's check value");
	// The test pad's GUID and the ID the driver gave its device (GAMEPAD_LOG)
	check_u(permanent_id("ff00f5e1536865657052617a6f007601", 0), 0x6da5842d, "the test pad's permanent ID in slot 0");
	check_u(permanent_id("ff00f5e1536865657052617a6f007601", 3), 0x6da5842e, "and in slot 3");

	const GamepadIdentity hid_n64 = ident('h', 0x057e, "Nintendo N64 Controller");
	const GamepadIdentity mfi_n64 = ident('m', GAMEPAD_VENDOR_APPLE, "N64 Controller");
	const GamepadIdentity hid_ps5 = ident('h', 0x054c, "PS5 Controller");
	SlotView pads[MAX_PADS];
	for (int i = 0; i < MAX_PADS; i++) {
		pads[i].connected = false;
		pads[i].id = 0;
	}

	SlotPlan p = plan_slot(pads, 7, hid_ps5);
	check(!p.already_open && p.slot == 0 && !p.drop[0] && !p.drop[1] && !p.drop[2] && !p.drop[3], "the first controller: slot 0");
	check(kept_twin_of(pads, mfi_n64) == -1, "no twin among no controllers");

	pads[0].connected = true; pads[0].id = 7; pads[0].ident = hid_ps5;
	p = plan_slot(pads, 7, hid_ps5);
	check(p.already_open, "the same controller again");
	p = plan_slot(pads, 8, hid_n64);
	check(!p.already_open && p.slot == 1, "the second controller: slot 1");

	// HIDAPI entry first: the MFi entry is left out before it is opened
	pads[1].connected = true; pads[1].id = 8; pads[1].ident = hid_n64;
	check(kept_twin_of(pads, mfi_n64) == 1, "the MFi twin of the controller in slot 1");
	check(kept_twin_of(pads, hid_n64) == -1 && kept_twin_of(pads, hid_ps5) == -1, "HIDAPI entries are nobody's twin");

	// MFi entry first, in slot 2: the HIDAPI entry takes its slot though slot 1 is free
	pads[1].connected = false;
	pads[2].connected = true; pads[2].id = 9; pads[2].ident = mfi_n64;
	p = plan_slot(pads, 8, hid_n64);
	check(!p.already_open && p.slot == 2 && p.drop[2] && !p.drop[0] && !p.drop[1] && !p.drop[3],
		"the HIDAPI entry takes its MFi twin's slot");
	p = plan_slot(pads, 10, hid_ps5);
	check(p.slot == 1 && !p.drop[2], "another controller takes the free slot and drops nobody");

	// A slot whose controller left keeps its identity; it is nobody's twin
	pads[2].connected = false;
	p = plan_slot(pads, 8, hid_n64);
	check(p.slot == 1 && !p.drop[2], "a controller that left is not a twin");

	for (int i = 0; i < MAX_PADS; i++) {
		pads[i].connected = true; pads[i].id = 20 + i; pads[i].ident = hid_ps5;
	}
	p = plan_slot(pads, 30, hid_n64);
	check(!p.already_open && p.slot == -1, "a fifth controller has no slot");
	pads[3].ident = mfi_n64;
	p = plan_slot(pads, 30, hid_n64);
	check(p.slot == 3 && p.drop[3], "unless it is the twin of one that is there");
}

static void test_stubs(void)
{
	const StubCall drv = split_r12(GAMEPAD_STUB_LAYOUT << GAMEPAD_STUB_LAYOUT_SHIFT | GAMEPAD_TICKLE);
	check(drv.layout == GAMEPAD_STUB_LAYOUT && drv.call == GAMEPAD_TICKLE, "r12 of this build's Tickle stub");
	const StubCall old = split_r12(GAMEPAD_PROBE_MAIN);
	check(old.layout == 0 && old.call == GAMEPAD_PROBE_MAIN, "r12 of a probe from before layouts");
	const StubCall next = split_r12(2 << GAMEPAD_STUB_LAYOUT_SHIFT | GAMEPAD_INIT);
	check(next.layout == 2 && next.call == GAMEPAD_INIT, "r12 of a later layout's stub");

	check_u(stub_header_offset(GAMEPAD_INIT), GAMEPAD_DATA_STUB_HEADER, "the driver's header");
	check_u(stub_header_offset(GAMEPAD_CALL_COUNT - 1), GAMEPAD_DATA_STUB_HEADER, "the driver's header, last call");
	check_u(stub_header_offset(GAMEPAD_PROBE_MAIN), GAMEPAD_PROBE_STUB_HEADER, "the probe's header");
	check(GAMEPAD_DATA_STUB_HEADER == 248 && GAMEPAD_PROBE_STUB_HEADER == 184 && GAMEPAD_STUB_LAYOUT == 1 &&
		GAMEPAD_CALL_COUNT == 25 && GAMEPAD_DATA_SIZE == 1280, "layout 1's numbers");
	check(stub_header_matches(GAMEPAD_STUB_MAGIC, GAMEPAD_STUB_LAYOUT) && !stub_header_matches(0, GAMEPAD_STUB_LAYOUT) &&
		!stub_header_matches(GAMEPAD_STUB_MAGIC, 0) && !stub_header_matches(GAMEPAD_STUB_MAGIC, 2) &&
		!stub_header_matches(0, 0), "the header a stub must carry");

	check_s(stub_refusal(0x10bd3f20, old, 0, 0),
		"guest 0x10bd3f20: refused the probe (call 100): its stub layout is 0; this build takes layout 1. "
		"Use the driver and probe made by tools/gamepad/mkdriver.py at this build's commit", "an old probe refused");
	check_s(stub_refusal(0x1000, next, 0, 0),
		"guest 0x1000: refused the driver (call 0): its stub layout is 2; this build takes layout 1. "
		"Use the driver and probe made by tools/gamepad/mkdriver.py at this build's commit", "a later driver refused");
	check_s(stub_refusal(0x1000, drv, 0x53526770, 7),
		"guest 0x1000: refused the driver (call 5): its stub layout is 1 but its header reads 53526770 00000007; "
		"this build takes layout 1. Use the driver and probe made by tools/gamepad/mkdriver.py at this build's commit",
		"a driver whose header disagrees refused");

	int tickles = 0;
	for (uint32_t call = 0; call < 256; call++)
		tickles += is_tickle(call);
	check(tickles == 3 && is_tickle(GAMEPAD_TICKLE) && is_tickle(GAMEPAD_SELECTOR_1 + 14) && is_tickle(GAMEPAD_SELECTOR_1 + 15),
		"the driver's Tickle and the devices' Tickle and InterruptTickle");
}

static void test_text(void)
{
	check_s(fourcc(four('g','m','p','d')), "gmpd", "a four-character code");
	check_s(fourcc(0x00417f20), ".A. ", "one with bytes that do not print");
	check_s(fourcc(0xe9414243), ".ABC", "one with a byte past ASCII");
	check_u(OUR_IDENTIFIER, 0x53526770, "our identifier, 'SRgp'");
	check_u(GAMEPAD_STUB_MAGIC, OUR_IDENTIFIER, "the stubs' magic is the same word");

	const uint32_t x = four('x','a','x','i'), z = four('z','a','x','i');
	check_s(value_text(KIND_AXIS, x, AXIS_MIDDLE), "  +0%  7fffffff", "a stick at rest");
	check_s(value_text(KIND_AXIS, x, 0xffffffff), "+100%  ffffffff", "a stick full right");
	check_s(value_text(KIND_AXIS, four('r','y','a','x'), 0), "-100%  00000000", "a stick full up");
	check_s(value_text(KIND_AXIS, z, 0), "   0%  00000000", "a trigger at rest");
	check_s(value_text(KIND_AXIS, z, 0xffffffff), " 100%  ffffffff", "a trigger full");
	check_s(value_text(KIND_AXIS, four('r','z','a','x'), 0x80000000), "  50%  80000000", "a trigger half way");
	check_s(value_text(KIND_DPAD, 0, PAD_UP), "up (3)", "the pad up");
	check_s(value_text(KIND_DPAD, 0, PAD_DOWN_LEFT), "down-left (8)", "the pad down and left");
	check_s(value_text(KIND_DPAD, 0, 9), "? (9)", "a pad value out of range");
	check_s(value_text(KIND_BUTTON, 0, 0), "up", "a button up");
	check_s(value_text(KIND_BUTTON, 0, 1), "down", "a button down");
	check_s(value_text(KIND_DELTA, 0, 0xfffc0000), "fffc0000", "another kind");
}

int main()
{
	test_controls();
	test_values();
	test_needs();
	test_need_values();
	test_selectors();
	test_slots();
	test_stubs();
	test_text();
	printf("%s, %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
	return failures ? 1 : 0;
}
