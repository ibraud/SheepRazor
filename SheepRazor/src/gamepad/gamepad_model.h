/*
 *  gamepad_model.h - A game controller in InputSprocket's terms: its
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
 *
 *  Rules only: no SDL, no guest memory and no emulator headers, so that
 *  tests/gamepad can run them alone. The host side (gamepad_host.cpp) and
 *  the guest side (gamepad.cpp, gamepad_probe.cpp) both build on this.
 */

#ifndef GAMEPAD_MODEL_H
#define GAMEPAD_MODEL_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "gamepad_stub.h"
#include "gamepad_twin.h"

namespace gamepad {

// --- ISp's values ---

inline constexpr uint32_t four(char a, char b, char c, char d)
{
	return ((uint32_t)(uint8_t)a << 24) | ((uint32_t)(uint8_t)b << 16) | ((uint32_t)(uint8_t)c << 8) | (uint8_t)d;
}

const uint32_t KIND_BUTTON = four('b','u','t','n');
const uint32_t KIND_DPAD = four('d','p','a','d');
const uint32_t KIND_AXIS = four('a','x','i','s');
const uint32_t KIND_DELTA = four('d','l','t','a');
const uint32_t KIND_MOVEMENT = four('m','o','v','e');
const uint32_t CLASS_GAMEPAD = four('g','m','p','d');
const uint32_t OUR_IDENTIFIER = four('S','R','g','p');

const uint32_t AXIS_MIDDLE = 0x7fffffff;
enum { PAD_IDLE, PAD_LEFT, PAD_UP_LEFT, PAD_UP, PAD_UP_RIGHT, PAD_RIGHT, PAD_DOWN_RIGHT, PAD_DOWN, PAD_DOWN_LEFT };

const uint32_t NEED_NO_MULTI_CONFIG = 1 << 0;	// Once one device takes it, no other may
const uint32_t NEED_UTILITY = 1 << 1;			// Such as quitting: for the keyboard
const uint32_t NEED_NO_AUTO_CONFIG = 1 << 4;

// Sizes of ISp's structures as they are laid out in guest memory
enum {
	NEED_SIZE = 92,				// Str63 name, short icon, byte player, byte group, kind, label, flags, 3 reserved
	DEVICE_DEF_SIZE = 92,		// Str63 name, class, identifier, permanent ID, flags, 3 more words
	ELEMENT_DEF_SIZE = 104,		// device, group, Str63 name, kind, label, config info, its length, data size, 3 reserved
	ELEMENT_INFO_SIZE = 272		// label, kind, Str255 name, 2 reserved
};

const int16_t OS_NO_ERR = 0;
const int16_t PARAM_ERR = -50;

// A four-character code as text, with a dot for what does not print
std::string fourcc(uint32_t v);

// --- The host's controls, in SDL 3's numbering (gamepad_host.cpp checks) ---

enum {
	AXIS_LEFT_X, AXIS_LEFT_Y, AXIS_RIGHT_X, AXIS_RIGHT_Y, AXIS_LEFT_TRIGGER, AXIS_RIGHT_TRIGGER,
	AXIS_COUNT
};

enum {
	BUTTON_SOUTH, BUTTON_EAST, BUTTON_WEST, BUTTON_NORTH, BUTTON_BACK, BUTTON_GUIDE, BUTTON_START,
	BUTTON_LEFT_STICK, BUTTON_RIGHT_STICK, BUTTON_LEFT_SHOULDER, BUTTON_RIGHT_SHOULDER,
	BUTTON_DPAD_UP, BUTTON_DPAD_DOWN, BUTTON_DPAD_LEFT, BUTTON_DPAD_RIGHT,
	BUTTON_MISC1, BUTTON_RIGHT_PADDLE1, BUTTON_LEFT_PADDLE1, BUTTON_RIGHT_PADDLE2, BUTTON_LEFT_PADDLE2,
	BUTTON_TOUCHPAD, BUTTON_MISC2, BUTTON_MISC3, BUTTON_MISC4, BUTTON_MISC5, BUTTON_MISC6,
	BUTTON_COUNT
};

const int MAX_PADS = 4;

// A controller's state, as the host side keeps it for the guest side
struct PadState {
	bool connected;
	uint32_t serial;				// Counts connections, so a slot's new controller is seen as new
	int16_t axis[AXIS_COUNT];
	uint32_t buttons;				// Bit per host button
};

// --- The controls of one controller, as ISp elements ---

enum Source {
	S_LEFT_X, S_LEFT_Y, S_RIGHT_X, S_RIGHT_Y, S_LEFT_TRIGGER, S_RIGHT_TRIGGER,
	S_DPAD,
	S_SOUTH, S_EAST, S_WEST, S_NORTH, S_LEFT_SHOULDER, S_RIGHT_SHOULDER,
	S_LEFT_STICK, S_RIGHT_STICK, S_START, S_BACK, S_GUIDE,
	S_STANDARD,				// Every controller has the controls above
	// Then the buttons only some controllers have, after the others so that
	// those keep their places in the element list
	S_MISC1 = S_STANDARD, S_RIGHT_PADDLE1, S_LEFT_PADDLE1, S_RIGHT_PADDLE2, S_LEFT_PADDLE2, S_TOUCHPAD,
	S_MISC2, S_MISC3, S_MISC4, S_MISC5, S_MISC6,
	S_COUNT
};
static_assert(S_COUNT <= 32, "a controller's controls are a bit mask");

struct Control {
	Source source;
	uint32_t kind;
	uint32_t label;
	uint32_t group;
	const char *name;
	int host;				// Host axis or button; -1 for the pad, which is four buttons
};

extern const Control controls[S_COUNT];

// The controls every controller has, as a mask of Sources
inline uint32_t standard_controls(void) { return (1u << S_STANDARD) - 1; }

// For the log: ", with Misc 1, Misc 2" for a mask's controls past the standard ones
std::string extras_text(uint32_t has);

// What ISpElement_New is told about an element besides its kind and label:
// for an axis whether it is symmetric (a byte), for a button its place among
// the device's buttons, for a pad eight zero bytes (an id, and whether it
// has only four directions)
struct ElementConfig {
	uint32_t length;		// 1, 4 or 8 bytes
	uint32_t value;			// The byte, or the word; the pad's are zero
};
ElementConfig element_config(Source s, int &buttons_so_far);

// Whether the driver reads a new element back into the log: the first of
// each kind, and the buttons only some controllers have
inline bool element_read_back(Source s) { return s == S_LEFT_X || s == S_DPAD || s == S_SOUTH || s >= S_STANDARD; }

// --- Values in ISp's terms ---

const int STICK_DEAD_ZONE = 3000;		// Out of 32767: resting sticks read as the middle

uint32_t stick_value(int16_t v);
uint32_t trigger_value(int16_t v);
uint32_t dpad_value(uint32_t buttons);
uint32_t control_value(const PadState &s, Source src);

// --- Choosing controls for an application's needs ---

enum Mode {
	M_SAME,					// The control as it is
	M_TRIGGER_AS_BUTTON,	// Down past half way
	M_PAD_AS_BUTTON,		// One direction of the pad (arg: 0 up, 1 down, 2 left, 3 right)
	M_STICK_AS_DELTA,		// Movement per tick, from a stick's deflection
	M_STICK_AS_MOVEMENT		// Left stick as ISp's movement data: x, y and a direction
};

struct Choice { Source source; Mode mode; int arg; };

// Whether the driver may serve a need with these flags; used: another
// device has taken it already
inline bool need_wanted(uint32_t flags, bool used)
{
	return !(used && (flags & NEED_NO_MULTI_CONFIG)) && !(flags & (NEED_UTILITY | NEED_NO_AUTO_CONFIG));
}

// The control for a need of this kind and label that none of taken has:
// first by label, then the next free control of a suitable kind
bool choose(const std::vector<Choice> &taken, uint32_t kind, uint32_t label, Choice &out);

const char *mode_name(Mode m);

// --- A need's value, from the control chosen for it ---

const double DELTA_PER_SECOND = 8.0;	// Full deflection, in ISp's delta units

inline uint32_t trigger_as_button(uint32_t value) { return value >= 0x80000000 ? 1 : 0; }

// arg: 0 up, 1 down, 2 left, 3 right
uint32_t pad_as_button(uint32_t buttons, int arg);

// How far a stick at value moved the view in dt seconds, as 16.16 fixed
// point. False when it did not move it at all: nothing to push.
bool stick_as_delta(uint32_t value, double dt, uint32_t &out);

// ISp's movement data, from the left stick; key changes when any of it does
struct Movement { uint32_t x, y, direction, key; };
Movement stick_as_movement(const PadState &s);

// --- The device's routines ---

// The name of a device routine's selector, for the log
const char *selector_name(int sel);

// --- Host controllers and slots ---

uint32_t crc32(const void *data, size_t len);

// ISp keeps settings per device under this number: the same model (SDL's
// GUID, as text) in the same slot gets them back
uint32_t permanent_id(const char *guid_text, int slot);

struct SlotView {
	bool connected;
	uint32_t id;					// The host's number for the controller
	GamepadIdentity ident;
};

// The slot of a controller already kept that the new one is only the MFi
// twin of (gamepad_twin.h), or -1
int kept_twin_of(const SlotView pads[MAX_PADS], const GamepadIdentity &me);

// Where a new controller goes. An MFi twin of it may have come first: it
// leaves, and the new one takes its slot, so that the slot does not hang
// on the order the host reports them in.
struct SlotPlan {
	bool already_open;				// Nothing to do
	bool drop[MAX_PADS];			// Its twins, which leave
	int slot;						// -1: all in use
};
SlotPlan plan_slot(const SlotView pads[MAX_PADS], uint32_t id, const GamepadIdentity &me);

// --- The stubs (gamepad_stub.h) ---

struct StubCall { uint32_t layout, call; };

inline StubCall split_r12(uint32_t r12)
{
	const StubCall c = { r12 >> GAMEPAD_STUB_LAYOUT_SHIFT, r12 & ((1u << GAMEPAD_STUB_LAYOUT_SHIFT) - 1) };
	return c;
}

// Where in its data section a stub of this build's layout keeps its header
inline uint32_t stub_header_offset(uint32_t call)
{
	return call == GAMEPAD_PROBE_MAIN ? (uint32_t)GAMEPAD_PROBE_STUB_HEADER : (uint32_t)GAMEPAD_DATA_STUB_HEADER;
}

inline bool stub_header_matches(uint32_t magic, uint32_t version)
{
	return magic == GAMEPAD_STUB_MAGIC && version == GAMEPAD_STUB_LAYOUT;
}

// What the log says of a refused stub. magic and version: its header, read
// only when its r12 carried this build's layout.
std::string stub_refusal(uint32_t toc, StubCall c, uint32_t magic, uint32_t version);

// ISp tickles drivers from interrupts; these are the calls it may do so with
inline bool is_tickle(uint32_t call)
{
	return call == GAMEPAD_TICKLE || call == GAMEPAD_SELECTOR_1 + 14 || call == GAMEPAD_SELECTOR_1 + 15;
}

// --- The probe's display ---

// An element's value as the probe shows it
std::string value_text(uint32_t kind, uint32_t label, uint32_t v);

}	// namespace gamepad

#endif
