/*
 *  gamepad_model.cpp - A game controller in InputSprocket's terms: its
 *  controls, their values, and which control serves which need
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
 */

#include "gamepad_model.h"

#include <stdio.h>
#include <string.h>

namespace gamepad {

std::string fourcc(uint32_t v)
{
	char s[5];
	for (int i = 0; i < 4; i++) {
		const char c = (char)(v >> (24 - 8 * i));
		s[i] = (c >= 32 && c < 127) ? c : '.';
	}
	s[4] = 0;
	return s;
}


/*
 *  The controls of one controller
 */

const Control controls[S_COUNT] = {
	{S_LEFT_X, KIND_AXIS, four('x','a','x','i'), 1, "Left Stick X", AXIS_LEFT_X},
	{S_LEFT_Y, KIND_AXIS, four('y','a','x','i'), 1, "Left Stick Y", AXIS_LEFT_Y},
	{S_RIGHT_X, KIND_AXIS, four('r','x','a','x'), 2, "Right Stick X", AXIS_RIGHT_X},
	{S_RIGHT_Y, KIND_AXIS, four('r','y','a','x'), 2, "Right Stick Y", AXIS_RIGHT_Y},
	{S_LEFT_TRIGGER, KIND_AXIS, four('z','a','x','i'), 0, "Left Trigger", AXIS_LEFT_TRIGGER},
	{S_RIGHT_TRIGGER, KIND_AXIS, four('r','z','a','x'), 0, "Right Trigger", AXIS_RIGHT_TRIGGER},
	{S_DPAD, KIND_DPAD, four('p','o','v','h'), 0, "D-Pad", -1},
	{S_SOUTH, KIND_BUTTON, four('f','i','r','e'), 0, "South Button", BUTTON_SOUTH},
	{S_EAST, KIND_BUTTON, four('n','o','n','e'), 0, "East Button", BUTTON_EAST},
	{S_WEST, KIND_BUTTON, four('n','o','n','e'), 0, "West Button", BUTTON_WEST},
	{S_NORTH, KIND_BUTTON, four('n','o','n','e'), 0, "North Button", BUTTON_NORTH},
	{S_LEFT_SHOULDER, KIND_BUTTON, four('n','o','n','e'), 0, "Left Shoulder", BUTTON_LEFT_SHOULDER},
	{S_RIGHT_SHOULDER, KIND_BUTTON, four('n','o','n','e'), 0, "Right Shoulder", BUTTON_RIGHT_SHOULDER},
	{S_LEFT_STICK, KIND_BUTTON, four('n','o','n','e'), 0, "Left Stick Button", BUTTON_LEFT_STICK},
	{S_RIGHT_STICK, KIND_BUTTON, four('n','o','n','e'), 0, "Right Stick Button", BUTTON_RIGHT_STICK},
	{S_START, KIND_BUTTON, four('p','a','u','s'), 0, "Start", BUTTON_START},
	{S_BACK, KIND_BUTTON, four('o','p','t','n'), 0, "Back", BUTTON_BACK},
	{S_GUIDE, KIND_BUTTON, four('n','o','n','e'), 0, "Guide", BUTTON_GUIDE},
	{S_MISC1, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 1", BUTTON_MISC1},
	{S_RIGHT_PADDLE1, KIND_BUTTON, four('n','o','n','e'), 0, "Right Paddle 1", BUTTON_RIGHT_PADDLE1},
	{S_LEFT_PADDLE1, KIND_BUTTON, four('n','o','n','e'), 0, "Left Paddle 1", BUTTON_LEFT_PADDLE1},
	{S_RIGHT_PADDLE2, KIND_BUTTON, four('n','o','n','e'), 0, "Right Paddle 2", BUTTON_RIGHT_PADDLE2},
	{S_LEFT_PADDLE2, KIND_BUTTON, four('n','o','n','e'), 0, "Left Paddle 2", BUTTON_LEFT_PADDLE2},
	{S_TOUCHPAD, KIND_BUTTON, four('n','o','n','e'), 0, "Touchpad", BUTTON_TOUCHPAD},
	{S_MISC2, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 2", BUTTON_MISC2},
	{S_MISC3, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 3", BUTTON_MISC3},
	{S_MISC4, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 4", BUTTON_MISC4},
	{S_MISC5, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 5", BUTTON_MISC5},
	{S_MISC6, KIND_BUTTON, four('n','o','n','e'), 0, "Misc 6", BUTTON_MISC6},
};

std::string extras_text(uint32_t has)
{
	std::string extras;
	for (int i = S_STANDARD; i < S_COUNT; i++)
		if ((has >> i) & 1) {
			extras += extras.empty() ? ", with " : ", ";
			extras += controls[i].name;
		}
	return extras;
}

ElementConfig element_config(Source s, int &buttons_so_far)
{
	ElementConfig c = { 0, 0 };
	switch (controls[s].kind) {
	case KIND_AXIS:
		c.length = 1;
		c.value = s <= S_RIGHT_Y ? 1 : 0;		// The sticks are symmetric, the triggers not
		break;
	case KIND_BUTTON:
		c.length = 4;
		c.value = buttons_so_far++;
		break;
	case KIND_DPAD:
		c.length = 8;
		break;
	}
	return c;
}


/*
 *  Values in ISp's terms
 */

uint32_t stick_value(int16_t v)
{
	int x = v;
	if (x > -STICK_DEAD_ZONE && x < STICK_DEAD_ZONE)
		return AXIS_MIDDLE;
	return (uint32_t)(((int64_t)x + 32768) * 0xffffffffLL / 65535);
}

uint32_t trigger_value(int16_t v)
{
	return v <= 0 ? 0 : (uint32_t)((int64_t)v * 0xffffffffLL / 32767);
}

// The direction of dx and dy, each -1, 0 or 1 (dy: 1 is down)
static uint32_t direction(int dx, int dy)
{
	static const uint8_t table[3][3] = {		// [dy + 1][dx + 1]
		{PAD_UP_LEFT, PAD_UP, PAD_UP_RIGHT},
		{PAD_LEFT, PAD_IDLE, PAD_RIGHT},
		{PAD_DOWN_LEFT, PAD_DOWN, PAD_DOWN_RIGHT}
	};
	return table[dy + 1][dx + 1];
}

uint32_t dpad_value(uint32_t buttons)
{
	const bool up = buttons & (1u << BUTTON_DPAD_UP);
	const bool down = buttons & (1u << BUTTON_DPAD_DOWN);
	const bool left = buttons & (1u << BUTTON_DPAD_LEFT);
	const bool right = buttons & (1u << BUTTON_DPAD_RIGHT);
	return direction((right ? 1 : 0) - (left ? 1 : 0), (down ? 1 : 0) - (up ? 1 : 0));
}

uint32_t control_value(const PadState &s, Source src)
{
	const Control &c = controls[src];
	if (src <= S_RIGHT_Y)
		return stick_value(s.axis[c.host]);
	if (src <= S_RIGHT_TRIGGER)
		return trigger_value(s.axis[c.host]);
	if (src == S_DPAD)
		return dpad_value(s.buttons);
	return (s.buttons >> c.host) & 1;
}


/*
 *  Choosing controls for an application's needs
 */

namespace {

struct Rule { uint32_t kind; uint32_t label; Source source; Mode mode; int arg; };

// A label of 0 serves any need of the kind
const Rule by_label[] = {
	{KIND_AXIS, four('x','a','x','i'), S_LEFT_X, M_SAME, 0},
	{KIND_AXIS, four('y','a','x','i'), S_LEFT_Y, M_SAME, 0},
	{KIND_AXIS, four('z','a','x','i'), S_RIGHT_X, M_SAME, 0},
	{KIND_AXIS, four('r','x','a','x'), S_RIGHT_X, M_SAME, 0},
	{KIND_AXIS, four('r','y','a','x'), S_RIGHT_Y, M_SAME, 0},
	{KIND_AXIS, four('r','z','a','x'), S_RIGHT_X, M_SAME, 0},
	{KIND_AXIS, four('t','h','r','t'), S_RIGHT_TRIGGER, M_SAME, 0},
	{KIND_AXIS, four('g','a','s','p'), S_RIGHT_TRIGGER, M_SAME, 0},
	{KIND_AXIS, four('b','r','a','k'), S_LEFT_TRIGGER, M_SAME, 0},
	{KIND_DELTA, four('x','d','l','t'), S_RIGHT_X, M_STICK_AS_DELTA, 0},
	{KIND_DELTA, four('y','d','l','t'), S_RIGHT_Y, M_STICK_AS_DELTA, 0},
	{KIND_BUTTON, four('f','i','r','e'), S_SOUTH, M_SAME, 0},
	{KIND_BUTTON, four('p','a','u','s'), S_START, M_SAME, 0},
	{KIND_BUTTON, four('o','p','t','n'), S_BACK, M_SAME, 0},
	{KIND_BUTTON, four('s','t','r','t'), S_BACK, M_SAME, 0},
	{KIND_DPAD, 0, S_DPAD, M_SAME, 0},
	{KIND_MOVEMENT, 0, S_LEFT_X, M_STICK_AS_MOVEMENT, 0},
};

// Then the next free control of a suitable kind, in this order
const Rule by_order[] = {
	{KIND_AXIS, 0, S_LEFT_X, M_SAME, 0},
	{KIND_AXIS, 0, S_LEFT_Y, M_SAME, 0},
	{KIND_AXIS, 0, S_RIGHT_X, M_SAME, 0},
	{KIND_AXIS, 0, S_RIGHT_Y, M_SAME, 0},
	{KIND_AXIS, 0, S_RIGHT_TRIGGER, M_SAME, 0},
	{KIND_AXIS, 0, S_LEFT_TRIGGER, M_SAME, 0},
	{KIND_DELTA, 0, S_RIGHT_X, M_STICK_AS_DELTA, 0},
	{KIND_DELTA, 0, S_RIGHT_Y, M_STICK_AS_DELTA, 0},
	{KIND_DELTA, 0, S_LEFT_X, M_STICK_AS_DELTA, 0},
	{KIND_DELTA, 0, S_LEFT_Y, M_STICK_AS_DELTA, 0},
	{KIND_BUTTON, 0, S_SOUTH, M_SAME, 0},
	{KIND_BUTTON, 0, S_EAST, M_SAME, 0},
	{KIND_BUTTON, 0, S_WEST, M_SAME, 0},
	{KIND_BUTTON, 0, S_NORTH, M_SAME, 0},
	{KIND_BUTTON, 0, S_RIGHT_SHOULDER, M_SAME, 0},
	{KIND_BUTTON, 0, S_LEFT_SHOULDER, M_SAME, 0},
	{KIND_BUTTON, 0, S_RIGHT_TRIGGER, M_TRIGGER_AS_BUTTON, 0},
	{KIND_BUTTON, 0, S_LEFT_TRIGGER, M_TRIGGER_AS_BUTTON, 0},
	{KIND_BUTTON, 0, S_RIGHT_STICK, M_SAME, 0},
	{KIND_BUTTON, 0, S_LEFT_STICK, M_SAME, 0},
	{KIND_BUTTON, 0, S_DPAD, M_PAD_AS_BUTTON, 0},
	{KIND_BUTTON, 0, S_DPAD, M_PAD_AS_BUTTON, 1},
	{KIND_BUTTON, 0, S_DPAD, M_PAD_AS_BUTTON, 2},
	{KIND_BUTTON, 0, S_DPAD, M_PAD_AS_BUTTON, 3},
	{KIND_BUTTON, 0, S_START, M_SAME, 0},
	{KIND_BUTTON, 0, S_BACK, M_SAME, 0},
};

bool is_taken(const std::vector<Choice> &taken, const Rule &r)
{
	for (size_t i = 0; i < taken.size(); i++)
		if (taken[i].source == r.source && taken[i].mode == r.mode && taken[i].arg == r.arg)
			return true;
	return false;
}

// The first free rule of the list for the kind, and for the label where the
// rule names one
bool first_free(const Rule *rules, size_t count, const std::vector<Choice> &taken, uint32_t kind, uint32_t label,
	Choice &out)
{
	for (size_t i = 0; i < count; i++) {
		const Rule &r = rules[i];
		if (r.kind == kind && (r.label == label || r.label == 0) && !is_taken(taken, r)) {
			out.source = r.source; out.mode = r.mode; out.arg = r.arg;
			return true;
		}
	}
	return false;
}

}	// namespace

bool choose(const std::vector<Choice> &taken, uint32_t kind, uint32_t label, Choice &out)
{
	return first_free(by_label, sizeof(by_label) / sizeof(by_label[0]), taken, kind, label, out) ||
		first_free(by_order, sizeof(by_order) / sizeof(by_order[0]), taken, kind, 0, out);
}

const char *mode_name(Mode m)
{
	switch (m) {
	case M_SAME: return "";
	case M_TRIGGER_AS_BUTTON: return " as button";
	case M_PAD_AS_BUTTON: return " direction as button";
	case M_STICK_AS_DELTA: return " as delta";
	case M_STICK_AS_MOVEMENT: return " as movement";
	}
	return "?";
}


/*
 *  A need's value, from the control chosen for it
 */

uint32_t pad_as_button(uint32_t buttons, int arg)
{
	static const int dir[4] = { BUTTON_DPAD_UP, BUTTON_DPAD_DOWN, BUTTON_DPAD_LEFT, BUTTON_DPAD_RIGHT };
	return (buttons >> dir[arg]) & 1;
}

bool stick_as_delta(uint32_t value, double dt, uint32_t &out)
{
	const double x = ((double)value - AXIS_MIDDLE) / AXIS_MIDDLE;
	const double delta = x * DELTA_PER_SECOND * dt;
	if (delta == 0)
		return false;
	out = (uint32_t)(int32_t)(delta * 65536.0);
	return true;
}

Movement stick_as_movement(const PadState &s)
{
	Movement m;
	m.x = control_value(s, S_LEFT_X);
	m.y = control_value(s, S_LEFT_Y);
	const int dx = m.x > 0xc0000000 ? 1 : (m.x < 0x40000000 ? -1 : 0);
	const int dy = m.y > 0xc0000000 ? 1 : (m.y < 0x40000000 ? -1 : 0);
	m.direction = direction(dx, dy);
	m.key = m.x ^ (m.y * 31) ^ (m.direction << 28);
	return m;
}


/*
 *  The device's routines
 */

const char *selector_name(int sel)
{
	// ISp 1.7 also asks for 19 to 22 (ADB re-initialisation and calibration,
	// as recalled); we answer nil, which it takes as "not supported"
	static const char *names[23] = {
		"?", "Init", "Stop", "GetSize", "HandleEvent", "Show", "Hide", "BeginConfiguration",
		"EndConfiguration", "GetIcon", "GetState", "SetState", "Dirty", "SetActive", "DialogItemHit",
		"Tickle", "InterruptTickle", "Draw", "Click",
		"ADBReInit (not offered)", "GetCalibration (not offered)", "SetCalibration (not offered)",
		"CalibrateDialog (not offered)"
	};
	return sel >= 1 && sel <= 22 ? names[sel] : "?";
}


/*
 *  Host controllers and slots
 */

uint32_t crc32(const void *data, size_t len)
{
	uint32_t c = 0xffffffff;
	const uint8_t *p = (const uint8_t *)data;
	while (len--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xedb88320 & (0 - (c & 1)));
	}
	return ~c;
}

uint32_t permanent_id(const char *guid_text, int slot)
{
	return crc32(guid_text, strlen(guid_text)) ^ (uint32_t)slot;
}

int kept_twin_of(const SlotView pads[MAX_PADS], const GamepadIdentity &me)
{
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && gamepad_is_mfi_twin(me, pads[i].ident))
			return i;
	return -1;
}

SlotPlan plan_slot(const SlotView pads[MAX_PADS], uint32_t id, const GamepadIdentity &me)
{
	SlotPlan plan;
	plan.already_open = false;
	plan.slot = -1;
	for (int i = 0; i < MAX_PADS; i++) {
		plan.drop[i] = false;
		if (pads[i].connected && pads[i].id == id)
			plan.already_open = true;
	}
	if (plan.already_open)
		return plan;
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && gamepad_is_mfi_twin(pads[i].ident, me)) {
			plan.drop[i] = true;
			if (plan.slot < 0)
				plan.slot = i;
		}
	for (int i = 0; i < MAX_PADS && plan.slot < 0; i++)
		if (!pads[i].connected)
			plan.slot = i;
	return plan;
}


/*
 *  The stubs
 */

std::string stub_refusal(uint32_t toc, StubCall c, uint32_t magic, uint32_t version)
{
	char header[64] = "";
	if (c.layout == GAMEPAD_STUB_LAYOUT)
		snprintf(header, sizeof(header), " but its header reads %08x %08x", magic, version);
	char line[320];
	snprintf(line, sizeof(line), "guest %#x: refused the %s (call %u): its stub layout is %u%s; "
		"this build takes layout %u. Use the driver and probe made by tools/gamepad/mkdriver.py at this build's commit",
		toc, c.call == GAMEPAD_PROBE_MAIN ? "probe" : "driver", c.call, c.layout, header, (unsigned)GAMEPAD_STUB_LAYOUT);
	return line;
}


/*
 *  The probe's display
 */

std::string value_text(uint32_t kind, uint32_t label, uint32_t v)
{
	char s[48];
	if (kind == KIND_AXIS && (label == four('x','a','x','i') || label == four('y','a','x','i') ||
			label == four('r','x','a','x') || label == four('r','y','a','x')))	// A stick: middle at rest
		snprintf(s, sizeof(s), "%+4d%%  %08x", (int)(((int64_t)v - (int64_t)AXIS_MIDDLE) * 100 / (int64_t)AXIS_MIDDLE), v);
	else if (kind == KIND_AXIS)
		snprintf(s, sizeof(s), "%4d%%  %08x", (int)((uint64_t)v * 100 / 0xffffffffull), v);
	else if (kind == KIND_DPAD) {
		static const char *dirs[9] = {"idle", "left", "up-left", "up", "up-right", "right", "down-right", "down", "down-left"};
		snprintf(s, sizeof(s), "%s (%u)", v < 9 ? dirs[v] : "?", v);
	} else if (kind == KIND_BUTTON)
		snprintf(s, sizeof(s), "%s", v ? "down" : "up");
	else
		snprintf(s, sizeof(s), "%08x", v);
	return s;
}

}	// namespace gamepad
