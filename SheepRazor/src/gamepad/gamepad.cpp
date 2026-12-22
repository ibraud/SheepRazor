/*
 *  gamepad.cpp - Host game controllers as InputSprocket devices in the guest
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
 *  The guest's InputSprocket (ISp) loads our driver fragment, whose every
 *  entry comes here. Each SDL gamepad becomes one ISp device with six
 *  axes, a pad and eleven buttons, in SDL's standard layout, then any
 *  misc, paddle or touchpad buttons the controller has. When an
 *  application starts ISp with a list of needs, the device's Init routine
 *  picks a control for each need it can serve; from then on the values are
 *  pushed both to the device's own elements and to the application's
 *  virtual elements.
 *
 *  Two threads meet here. SDL's event thread keeps a snapshot of every
 *  controller under a lock; the emulation thread reads it whenever ISp
 *  gives the driver time, and is the only one to call guest code.
 *
 *  ISp's structures and constants are described where they are defined
 *  below, in our own words. How they were found is in PLAN.md's gamepad
 *  section before it was shortened: git show d2c3d858:PLAN.md.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "thunks.h"
#include "prefs.h"
#include "gamepad.h"
#include "gamepad_twin.h"

// Calls guest code with eight arguments (sheepshaver_glue.cpp); the others
// are declared in sysdeps.h
extern uint32 call_macos8(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4,
	uint32 arg5, uint32 arg6, uint32 arg7, uint32 arg8);

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>

// Follow the build's own choice of SDL (USE_SDL3, from configure or the
// Xcode project), not whichever headers are installed: an SDL2 build on a
// machine that also has SDL3's headers links no SDL3 library.
#if defined(USE_SDL3)
#include "my_sdl.h"
#define GAMEPAD_HAVE_SDL3 1
#endif

#ifndef GAMEPAD_HAVE_SDL3

// Builds without SDL3 have no game controllers for the guest
void GamepadInit(void) {}
void GamepadExit(void) {}
uint32 GamepadEntry(void) { return 0; }
uint32 GamepadDispatch(uint32, uint32, const uint32 *, uint32) { return (uint32)-50; }
bool GamepadEvent(const SDL_Event *) { return false; }
std::string GamepadTestCommand(const char *) { return "err this build has no gamepad support"; }

#else

namespace {

// --- Log (GAMEPAD_LOG=FILE) ---

FILE *log_file = NULL;
bool log_checked = false;

void glog(const char *fmt, ...)
{
	if (!log_checked) {
		log_checked = true;
		const char *path = getenv("GAMEPAD_LOG");
		if (path)
			log_file = fopen(path, "a");
	}
	if (!log_file)
		return;
	fprintf(log_file, "%8.3f ", SDL_GetTicks() / 1000.0);
	va_list ap;
	va_start(ap, fmt);
	vfprintf(log_file, fmt, ap);
	va_end(ap);
	fputc('\n', log_file);
	fflush(log_file);
}

std::string fourcc(uint32 v)
{
	char s[5];
	for (int i = 0; i < 4; i++) {
		const char c = (char)(v >> (24 - 8 * i));
		s[i] = (c >= 32 && c < 127) ? c : '.';
	}
	s[4] = 0;
	return s;
}

std::string pstring(uint32 addr)
{
	const int len = ReadMacInt8(addr);
	std::string s;
	for (int i = 0; i < len; i++) {
		const char c = (char)ReadMacInt8(addr + 1 + i);
		s += (c >= 32 && c < 127) ? c : '?';
	}
	return s;
}

// The program running now, from the low-memory global CurApName, which the
// Process Manager switches with each program
std::string program_name(void)
{
	std::string s = pstring(0x910);
	if (s.size() > 31)
		s.resize(31);
	return s;
}

void write_pstring(uint32 addr, const std::string &s, int max)
{
	const int len = (int)s.size() < max ? (int)s.size() : max;
	WriteMacInt8(addr, len);
	for (int i = 0; i < len; i++) {
		const unsigned char c = s[i];
		WriteMacInt8(addr + 1 + i, c < 128 ? c : '?');	// ASCII is the same in Mac Roman
	}
}

// --- ISp's values ---

const uint32 KIND_BUTTON = FOURCC('b','u','t','n');
const uint32 KIND_DPAD = FOURCC('d','p','a','d');
const uint32 KIND_AXIS = FOURCC('a','x','i','s');
const uint32 KIND_DELTA = FOURCC('d','l','t','a');
const uint32 KIND_MOVEMENT = FOURCC('m','o','v','e');
const uint32 CLASS_GAMEPAD = FOURCC('g','m','p','d');
const uint32 OUR_IDENTIFIER = FOURCC('S','R','g','p');

const uint32 AXIS_MIDDLE = 0x7fffffff;
enum { PAD_IDLE, PAD_LEFT, PAD_UP_LEFT, PAD_UP, PAD_UP_RIGHT, PAD_RIGHT, PAD_DOWN_RIGHT, PAD_DOWN, PAD_DOWN_LEFT };

const uint32 NEED_NO_MULTI_CONFIG = 1 << 0;	// Once one device takes it, no other may
const uint32 NEED_UTILITY = 1 << 1;			// Such as quitting: for the keyboard
const uint32 NEED_NO_AUTO_CONFIG = 1 << 4;

// Sizes of ISp's structures as they are laid out in guest memory
enum {
	NEED_SIZE = 92,				// Str63 name, short icon, byte player, byte group, kind, label, flags, 3 reserved
	DEVICE_DEF_SIZE = 92,		// Str63 name, class, identifier, permanent ID, flags, 3 more words
	ELEMENT_DEF_SIZE = 104,		// device, group, Str63 name, kind, label, config info, its length, data size, 3 reserved
	ELEMENT_INFO_SIZE = 272		// label, kind, Str255 name, 2 reserved
};

const int16 OS_NO_ERR = 0;
const int16 PARAM_ERR = -50;

// --- The controls of one controller ---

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
	uint32 kind;
	uint32 label;
	uint32 group;
	const char *name;
	int sdl;				// SDL axis or button
};

const Control controls[S_COUNT] = {
	{S_LEFT_X, KIND_AXIS, FOURCC('x','a','x','i'), 1, "Left Stick X", SDL_GAMEPAD_AXIS_LEFTX},
	{S_LEFT_Y, KIND_AXIS, FOURCC('y','a','x','i'), 1, "Left Stick Y", SDL_GAMEPAD_AXIS_LEFTY},
	{S_RIGHT_X, KIND_AXIS, FOURCC('r','x','a','x'), 2, "Right Stick X", SDL_GAMEPAD_AXIS_RIGHTX},
	{S_RIGHT_Y, KIND_AXIS, FOURCC('r','y','a','x'), 2, "Right Stick Y", SDL_GAMEPAD_AXIS_RIGHTY},
	{S_LEFT_TRIGGER, KIND_AXIS, FOURCC('z','a','x','i'), 0, "Left Trigger", SDL_GAMEPAD_AXIS_LEFT_TRIGGER},
	{S_RIGHT_TRIGGER, KIND_AXIS, FOURCC('r','z','a','x'), 0, "Right Trigger", SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
	{S_DPAD, KIND_DPAD, FOURCC('p','o','v','h'), 0, "D-Pad", -1},
	{S_SOUTH, KIND_BUTTON, FOURCC('f','i','r','e'), 0, "South Button", SDL_GAMEPAD_BUTTON_SOUTH},
	{S_EAST, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "East Button", SDL_GAMEPAD_BUTTON_EAST},
	{S_WEST, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "West Button", SDL_GAMEPAD_BUTTON_WEST},
	{S_NORTH, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "North Button", SDL_GAMEPAD_BUTTON_NORTH},
	{S_LEFT_SHOULDER, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Left Shoulder", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
	{S_RIGHT_SHOULDER, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Right Shoulder", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
	{S_LEFT_STICK, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Left Stick Button", SDL_GAMEPAD_BUTTON_LEFT_STICK},
	{S_RIGHT_STICK, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Right Stick Button", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
	{S_START, KIND_BUTTON, FOURCC('p','a','u','s'), 0, "Start", SDL_GAMEPAD_BUTTON_START},
	{S_BACK, KIND_BUTTON, FOURCC('o','p','t','n'), 0, "Back", SDL_GAMEPAD_BUTTON_BACK},
	{S_GUIDE, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Guide", SDL_GAMEPAD_BUTTON_GUIDE},
	{S_MISC1, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 1", SDL_GAMEPAD_BUTTON_MISC1},
	{S_RIGHT_PADDLE1, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Right Paddle 1", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
	{S_LEFT_PADDLE1, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Left Paddle 1", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
	{S_RIGHT_PADDLE2, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Right Paddle 2", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
	{S_LEFT_PADDLE2, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Left Paddle 2", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
	{S_TOUCHPAD, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Touchpad", SDL_GAMEPAD_BUTTON_TOUCHPAD},
	{S_MISC2, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 2", SDL_GAMEPAD_BUTTON_MISC2},
	{S_MISC3, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 3", SDL_GAMEPAD_BUTTON_MISC3},
	{S_MISC4, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 4", SDL_GAMEPAD_BUTTON_MISC4},
	{S_MISC5, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 5", SDL_GAMEPAD_BUTTON_MISC5},
	{S_MISC6, KIND_BUTTON, FOURCC('n','o','n','e'), 0, "Misc 6", SDL_GAMEPAD_BUTTON_MISC6},
};

// The face buttons' names follow the controller's own labels where SDL knows them
const char *face_name(SDL_Gamepad *gp, Source s)
{
	static const SDL_GamepadButton face[4] = {
		SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH
	};
	switch (SDL_GetGamepadButtonLabel(gp, face[s - S_SOUTH])) {
	case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
	case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
	case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
	case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
	case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Cross";
	case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Circle";
	case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Square";
	case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Triangle";
	default: return controls[s].name;
	}
}

// --- The snapshot, written by SDL's event thread ---

const int MAX_PADS = 4;

struct HostPad {
	bool connected;
	SDL_JoystickID id;
	SDL_Gamepad *gamepad;			// Event thread only
	std::string name;
	std::string control_names[S_COUNT];
	uint32 has;						// Bit per Source: the controls it has
	uint32 permanent_id;
	int16 axis[6];
	uint32 buttons;					// Bit per SDL gamepad button
	uint32 serial;					// Counts connections, so a slot's new controller is seen as new
	GamepadIdentity ident;			// To tell a controller that SDL lists twice
};

HostPad pads[MAX_PADS];
SDL_Mutex *pad_lock = NULL;
uint32 next_serial = 1;
bool enabled = false;

struct PadState {
	bool connected;
	uint32 serial;
	int16 axis[6];
	uint32 buttons;
};

PadState read_pad(int slot)
{
	PadState s;
	SDL_LockMutex(pad_lock);
	s.connected = pads[slot].connected;
	s.serial = pads[slot].serial;
	memcpy(s.axis, pads[slot].axis, sizeof(s.axis));
	s.buttons = pads[slot].buttons;
	SDL_UnlockMutex(pad_lock);
	return s;
}

uint32 crc32(const void *data, size_t len)
{
	uint32 c = 0xffffffff;
	const uint8 *p = (const uint8 *)data;
	while (len--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xedb88320 & (0 - (c & 1)));
	}
	return ~c;
}

// What SDL says of a controller, logged with every decision about it, so
// that a log shows why a controller was taken or left out
GamepadIdentity identify(SDL_JoystickID id)
{
	GamepadIdentity me;
	const SDL_GUID guid = SDL_GetGamepadGUIDForID(id);
	me.backend = (char)guid.data[14];
	me.vendor = SDL_GetGamepadVendorForID(id);
	me.product = SDL_GetGamepadProductForID(id);
	const char *name = SDL_GetGamepadNameForID(id);
	me.name = name ? name : "";
	char text[64];
	SDL_GUIDToString(guid, text, sizeof(text));
	const char *path = SDL_GetGamepadPathForID(id);
	glog("host: gamepad %u \"%s\": %s (%#x), vendor %04x, product %04x, path %s, guid %s", (unsigned)id,
		me.name.c_str(), gamepad_backend_name(me.backend), (unsigned)(uint8)me.backend, me.vendor, me.product,
		path ? path : "none", text);
	return me;
}

void pad_added(SDL_JoystickID id)
{
	const GamepadIdentity me = identify(id);
	SDL_LockMutex(pad_lock);
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && gamepad_is_mfi_twin(me, pads[i].ident)) {
			const SDL_JoystickID twin = pads[i].id;
			const std::string twin_name = pads[i].name;
			SDL_UnlockMutex(pad_lock);
			glog("host: gamepad %u dropped: the same controller as gamepad %u \"%s\"", (unsigned)id,
				(unsigned)twin, twin_name.c_str());
			return;
		}
	SDL_UnlockMutex(pad_lock);

	SDL_Gamepad *gp = SDL_OpenGamepad(id);
	if (!gp) {
		glog("host: gamepad %u would not open: %s", (unsigned)id, SDL_GetError());
		return;
	}
	SDL_LockMutex(pad_lock);
	int slot = -1;
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && pads[i].id == id) {		// Already open
			SDL_UnlockMutex(pad_lock);
			SDL_CloseGamepad(gp);
			return;
		}
	// An MFi twin of this controller may have come first: it leaves, and
	// this one takes its slot, so that the slot does not hang on the order
	// SDL reports them in
	SDL_Gamepad *twins[MAX_PADS];
	int twin_count = 0;
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && gamepad_is_mfi_twin(pads[i].ident, me)) {
			glog("host: gamepad %u dropped from slot %d: the same controller as gamepad %u \"%s\"",
				(unsigned)pads[i].id, i, (unsigned)id, me.name.c_str());
			pads[i].connected = false;
			twins[twin_count++] = pads[i].gamepad;
			pads[i].gamepad = NULL;
			if (slot < 0)
				slot = i;
		}
	for (int i = 0; i < MAX_PADS && slot < 0; i++)
		if (!pads[i].connected)
			slot = i;
	if (slot < 0) {
		SDL_UnlockMutex(pad_lock);
		SDL_CloseGamepad(gp);
		glog("host: gamepad %u ignored, %d already in use", (unsigned)id, MAX_PADS);
		return;
	}
	HostPad &p = pads[slot];
	p.connected = true;
	p.id = id;
	p.gamepad = gp;
	const char *name = SDL_GetGamepadName(gp);
	p.name = name ? name : "Gamepad";
	for (int i = 0; i < S_COUNT; i++)
		p.control_names[i] = (i >= S_SOUTH && i <= S_NORTH) ? face_name(gp, (Source)i) : controls[i].name;
	p.has = (1u << S_STANDARD) - 1;
	std::string extras;
	for (int i = S_STANDARD; i < S_COUNT; i++)
		if (SDL_GamepadHasButton(gp, (SDL_GamepadButton)controls[i].sdl)) {
			p.has |= 1u << i;
			extras += extras.empty() ? ", with " : ", ";
			extras += controls[i].name;
		}
	// ISp keeps settings per device under this number: the same model in
	// the same slot gets them back
	char guid[64];
	SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof(guid));
	p.permanent_id = crc32(guid, strlen(guid)) ^ (uint32)slot;
	for (int a = 0; a < 6; a++)
		p.axis[a] = SDL_GetGamepadAxis(gp, (SDL_GamepadAxis)a);
	p.buttons = 0;
	for (int b = 0; b < 32 && b < SDL_GAMEPAD_BUTTON_COUNT; b++)
		if (SDL_GetGamepadButton(gp, (SDL_GamepadButton)b))
			p.buttons |= 1u << b;
	p.serial = next_serial++;
	p.ident = me;
	SDL_UnlockMutex(pad_lock);
	glog("host: gamepad %u \"%s\" kept, in slot %d%s", (unsigned)id, p.name.c_str(), slot, extras.c_str());
	for (int i = 0; i < twin_count; i++)
		if (twins[i])
			SDL_CloseGamepad(twins[i]);
}

void pad_removed(SDL_JoystickID id)
{
	SDL_Gamepad *gp = NULL;
	SDL_LockMutex(pad_lock);
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && pads[i].id == id) {
			pads[i].connected = false;
			gp = pads[i].gamepad;
			pads[i].gamepad = NULL;
			glog("host: gamepad %u left slot %d", (unsigned)id, i);
		}
	SDL_UnlockMutex(pad_lock);
	if (gp)
		SDL_CloseGamepad(gp);
}

// --- The test controller (testctl "pad", and the probe) ---

SDL_JoystickID virtual_id = 0;
SDL_Joystick *virtual_joystick = NULL;

// South to the pad's right, then two of the buttons only some controllers
// have, and not the others between them: SDL's buttons for a controller
// like Nintendo's N64 one
const uint32 VIRTUAL_BUTTONS = ((1u << (SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1)) - 1) |
	(1u << SDL_GAMEPAD_BUTTON_MISC1) | (1u << SDL_GAMEPAD_BUTTON_MISC2);
const char VIRTUAL_NAME[] = "SheepRazor Test Gamepad";

bool virtual_attach(std::string &err)
{
	if (virtual_id)
		return true;
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = 0;
	for (int b = 0; b < 32; b++)
		desc.nbuttons += (VIRTUAL_BUTTONS >> b) & 1;
	desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
	desc.button_mask = VIRTUAL_BUTTONS;
	desc.name = VIRTUAL_NAME;	// SDL makes its GUID from this, so ISp's saved settings for it stay
	virtual_id = SDL_AttachVirtualJoystick(&desc);
	if (!virtual_id) {
		err = SDL_GetError();
		return false;
	}
	virtual_joystick = SDL_OpenJoystick(virtual_id);
	if (!virtual_joystick) {
		err = SDL_GetError();
		SDL_DetachVirtualJoystick(virtual_id);
		virtual_id = 0;
		return false;
	}
	glog("test: virtual gamepad %u attached", (unsigned)virtual_id);
	return true;
}

void virtual_detach(void)
{
	if (!virtual_id)
		return;
	SDL_CloseJoystick(virtual_joystick);
	SDL_DetachVirtualJoystick(virtual_id);
	glog("test: virtual gamepad %u detached", (unsigned)virtual_id);
	virtual_joystick = NULL;
	virtual_id = 0;
}

bool virtual_axis(int axis, int value)
{
	return virtual_joystick && SDL_SetJoystickVirtualAxis(virtual_joystick, axis, (Sint16)value);
}

// button: an SDL gamepad button. SDL numbers the joystick's own buttons in
// the mask's order, leaving out those it does not have.
bool virtual_button(int button, bool down)
{
	if (!virtual_joystick || button < 0 || button >= 32 || !((VIRTUAL_BUTTONS >> button) & 1))
		return false;
	int index = 0;
	for (int b = 0; b < button; b++)
		index += (VIRTUAL_BUTTONS >> b) & 1;
	return SDL_SetJoystickVirtualButton(virtual_joystick, index, down);
}

// --- Values in ISp's terms ---

const int STICK_DEAD_ZONE = 3000;		// Out of 32767: resting sticks read as the middle

uint32 stick_value(int16 v)
{
	int x = v;
	if (x > -STICK_DEAD_ZONE && x < STICK_DEAD_ZONE)
		return AXIS_MIDDLE;
	return (uint32)(((int64)x + 32768) * 0xffffffffLL / 65535);
}

uint32 trigger_value(int16 v)
{
	return v <= 0 ? 0 : (uint32)((int64)v * 0xffffffffLL / 32767);
}

uint32 dpad_value(uint32 buttons)
{
	const bool up = buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_UP);
	const bool down = buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN);
	const bool left = buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT);
	const bool right = buttons & (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
	const int dx = (right ? 1 : 0) - (left ? 1 : 0);
	const int dy = (down ? 1 : 0) - (up ? 1 : 0);
	static const uint8 table[3][3] = {		// [dy + 1][dx + 1]
		{PAD_UP_LEFT, PAD_UP, PAD_UP_RIGHT},
		{PAD_LEFT, PAD_IDLE, PAD_RIGHT},
		{PAD_DOWN_LEFT, PAD_DOWN, PAD_DOWN_RIGHT}
	};
	return table[dy + 1][dx + 1];
}

uint32 control_value(const PadState &s, Source src)
{
	const Control &c = controls[src];
	if (src <= S_RIGHT_Y)
		return stick_value(s.axis[c.sdl]);
	if (src <= S_RIGHT_TRIGGER)
		return trigger_value(s.axis[c.sdl]);
	if (src == S_DPAD)
		return dpad_value(s.buttons);
	return (s.buttons >> c.sdl) & 1;
}

// --- The driver, as each loaded copy of it sees the guest ---

enum Mode {
	M_SAME,					// The control as it is
	M_TRIGGER_AS_BUTTON,	// Down past half way
	M_PAD_AS_BUTTON,		// One direction of the pad (arg: 0 up, 1 down, 2 left, 3 right)
	M_STICK_AS_DELTA,		// Movement per tick, from a stick's deflection
	M_STICK_AS_MOVEMENT		// Left stick as ISp's movement data: x, y and a direction
};

struct Binding {
	uint32 element;			// The application's virtual element
	Source source;
	Mode mode;
	int arg;
	uint32 last;
	bool pushed;
};

struct Element {
	Source source;
	uint32 ref;
	uint32 last;
	bool pushed;
};

struct Device {
	int slot;
	uint32 serial;
	uint32 ref;
	bool active;
	bool released;					// Its controller went away, and its controls were let go
	std::vector<Element> elements;
	std::vector<Binding> bindings;
	uint64 last_tick_us;
};

struct Copy {
	bool loaded;					// FindAndLoadDevices was called
	std::vector<Device> devices;
	std::map<uint32, bool> selectors_seen;
	uint32 calls[GAMEPAD_CALL_COUNT];
};

std::map<uint32, Copy> copies;		// By data section address (r2)

uint32 import(uint32 toc, int which)
{
	return ReadMacInt32(toc + GAMEPAD_DATA_IMPORTS + 4 * which);
}

uint32 call_tvect(uint32 toc, int call)
{
	return toc + GAMEPAD_DATA_TVECTS + 8 * (call - 2);
}

// Scratch room in the copy's data section, for arguments to ISp
enum {
	SCR_TIME = 0,					// AbsoluteTime, 8 bytes
	SCR_OUT = 8,					// A returned reference
	SCR_CONFIG = 12,				// An element's configuration info, at most 8 bytes
	SCR_MOVEMENT = 20,				// 12 bytes of movement data
	SCR_DEVICE_DEF = 32,			// 92 bytes
	SCR_ELEMENT_DEF = 128,			// 104 bytes
	SCR_READ_BACK = 256,			// 272 bytes
	SCR_END = 528
};

uint32 scratch(uint32 toc, int at)
{
	return toc + GAMEPAD_DATA_SCRATCH + at;
}

Device *find_device(Copy &c, uint32 slot)
{
	for (size_t i = 0; i < c.devices.size(); i++)
		if (c.devices[i].slot == (int)slot)
			return &c.devices[i];
	return NULL;
}

void release_device(uint32 toc, Device &d);

// Take the device out of the list before calling this: ISp may tickle the
// others meanwhile
void dispose_device(uint32 toc, Device &d)
{
	release_device(toc, d);
	for (size_t i = 0; i < d.elements.size(); i++)
		call_macos1(import(toc, ISP_ELEMENT_DISPOSE), d.elements[i].ref);
	const int16 err = (int16)call_macos1(import(toc, ISP_DEVICE_DISPOSE), d.ref);
	glog("guest %#x: device for slot %d disposed (%d)", toc, d.slot, err);
}

bool create_device(uint32 toc, Copy &c, int slot)
{
	std::string name, names[S_COUNT];
	uint32 has, permanent_id, serial;
	SDL_LockMutex(pad_lock);
	if (!pads[slot].connected) {
		SDL_UnlockMutex(pad_lock);
		return false;
	}
	name = pads[slot].name;
	for (int i = 0; i < S_COUNT; i++)
		names[i] = pads[slot].control_names[i];
	has = pads[slot].has;
	permanent_id = pads[slot].permanent_id;
	serial = pads[slot].serial;
	SDL_UnlockMutex(pad_lock);

	const uint32 def = scratch(toc, SCR_DEVICE_DEF);
	Mac_memset(def, 0, DEVICE_DEF_SIZE);
	write_pstring(def, name, 63);
	WriteMacInt32(def + 64, CLASS_GAMEPAD);
	WriteMacInt32(def + 68, OUR_IDENTIFIER);
	WriteMacInt32(def + 72, permanent_id);
	const uint32 out = scratch(toc, SCR_OUT);
	WriteMacInt32(out, 0);
	const uint32 meta = call_tvect(toc, GAMEPAD_METAHANDLER);
	int16 err = (int16)call_macos4(import(toc, ISP_DEVICE_NEW), def, meta, slot, out);
	if (err) {
		glog("guest %#x: ISpDevice_New for slot %d failed (%d)", toc, slot, err);
		return false;
	}
	Device d;
	d.slot = slot;
	d.serial = serial;
	d.ref = ReadMacInt32(out);
	d.active = true;
	d.released = false;
	d.last_tick_us = 0;
	glog("guest %#x: device %#x \"%s\" for slot %d", toc, d.ref, name.c_str(), slot);

	// Read the definition back, to check our idea of its layout
	const uint32 back = scratch(toc, SCR_READ_BACK);
	Mac_memset(back, 0, DEVICE_DEF_SIZE);
	err = (int16)call_macos3(import(toc, ISP_DEVICE_GET_DEFINITION), d.ref, DEVICE_DEF_SIZE, back);
	glog("guest %#x: read back (%d): \"%s\" class %s identifier %s id %#x", toc, err,
		pstring(back).c_str(), fourcc(ReadMacInt32(back + 64)).c_str(), fourcc(ReadMacInt32(back + 68)).c_str(),
		ReadMacInt32(back + 72));

	int buttons = 0;
	for (int i = 0; i < S_COUNT; i++) {
		if (!((has >> i) & 1))
			continue;
		const Control &ctl = controls[i];
		const uint32 el = scratch(toc, SCR_ELEMENT_DEF);
		Mac_memset(el, 0, ELEMENT_DEF_SIZE);
		WriteMacInt32(el + 0, d.ref);
		WriteMacInt32(el + 4, ctl.group);
		write_pstring(el + 8, names[i], 63);
		WriteMacInt32(el + 72, ctl.kind);
		WriteMacInt32(el + 76, ctl.label);
		// Configuration info: for an axis whether it is symmetric, for a
		// button its place in the order, for a pad an id and whether it has
		// only four directions
		const uint32 config = scratch(toc, SCR_CONFIG);
		Mac_memset(config, 0, 8);
		if (ctl.kind == KIND_AXIS) {
			WriteMacInt8(config, i <= S_RIGHT_Y ? 1 : 0);
			WriteMacInt32(el + 80, config);
			WriteMacInt32(el + 84, 1);
		} else if (ctl.kind == KIND_BUTTON) {
			WriteMacInt32(config, buttons++);
			WriteMacInt32(el + 80, config);
			WriteMacInt32(el + 84, 4);
		} else if (ctl.kind == KIND_DPAD) {
			WriteMacInt32(el + 80, config);
			WriteMacInt32(el + 84, 8);
		}
		WriteMacInt32(el + 88, 4);						// Data size
		WriteMacInt32(out, 0);
		err = (int16)call_macos2(import(toc, ISP_ELEMENT_NEW), el, out);
		if (err) {
			glog("guest %#x: ISpElement_New for \"%s\" failed (%d)", toc, ctl.name, err);
			continue;
		}
		Element e;
		e.source = ctl.source;
		e.ref = ReadMacInt32(out);
		e.last = 0;
		e.pushed = false;
		d.elements.push_back(e);
		if (i == 0 || i == S_DPAD || i == S_SOUTH || i >= S_STANDARD) {
			Mac_memset(back, 0, ELEMENT_INFO_SIZE);
			err = (int16)call_macos2(import(toc, ISP_ELEMENT_GET_INFO), e.ref, back);
			glog("guest %#x: element %#x read back (%d): label %s kind %s \"%s\"", toc, e.ref, err,
				fourcc(ReadMacInt32(back)).c_str(), fourcc(ReadMacInt32(back + 4)).c_str(), pstring(back + 8).c_str());
		}
	}
	c.devices.push_back(d);
	return true;
}

// Devices for controllers that came, none for those that went
void sync_devices(uint32 toc, Copy &c)
{
	for (size_t i = 0; i < c.devices.size(); ) {
		const PadState s = read_pad(c.devices[i].slot);
		if (!s.connected || s.serial != c.devices[i].serial) {
			Device gone = c.devices[i];
			c.devices.erase(c.devices.begin() + i);
			dispose_device(toc, gone);
		} else
			i++;
	}
	for (int slot = 0; slot < MAX_PADS; slot++) {
		if (find_device(c, slot))
			continue;
		if (read_pad(slot).connected)
			create_device(toc, c, slot);
	}
}

// --- Choosing controls for an application's needs ---

struct Choice { Source source; Mode mode; int arg; };

bool taken(const std::vector<Binding> &b, Source s, Mode m, int arg)
{
	for (size_t i = 0; i < b.size(); i++)
		if (b[i].source == s && b[i].mode == m && b[i].arg == arg)
			return true;
	return false;
}

bool choose(const std::vector<Binding> &b, uint32 kind, uint32 label, Choice &out)
{
	struct Rule { uint32 kind; uint32 label; Source source; Mode mode; int arg; };
	static const Rule by_label[] = {
		{KIND_AXIS, FOURCC('x','a','x','i'), S_LEFT_X, M_SAME, 0},
		{KIND_AXIS, FOURCC('y','a','x','i'), S_LEFT_Y, M_SAME, 0},
		{KIND_AXIS, FOURCC('z','a','x','i'), S_RIGHT_X, M_SAME, 0},
		{KIND_AXIS, FOURCC('r','x','a','x'), S_RIGHT_X, M_SAME, 0},
		{KIND_AXIS, FOURCC('r','y','a','x'), S_RIGHT_Y, M_SAME, 0},
		{KIND_AXIS, FOURCC('r','z','a','x'), S_RIGHT_X, M_SAME, 0},
		{KIND_AXIS, FOURCC('t','h','r','t'), S_RIGHT_TRIGGER, M_SAME, 0},
		{KIND_AXIS, FOURCC('g','a','s','p'), S_RIGHT_TRIGGER, M_SAME, 0},
		{KIND_AXIS, FOURCC('b','r','a','k'), S_LEFT_TRIGGER, M_SAME, 0},
		{KIND_DELTA, FOURCC('x','d','l','t'), S_RIGHT_X, M_STICK_AS_DELTA, 0},
		{KIND_DELTA, FOURCC('y','d','l','t'), S_RIGHT_Y, M_STICK_AS_DELTA, 0},
		{KIND_BUTTON, FOURCC('f','i','r','e'), S_SOUTH, M_SAME, 0},
		{KIND_BUTTON, FOURCC('p','a','u','s'), S_START, M_SAME, 0},
		{KIND_BUTTON, FOURCC('o','p','t','n'), S_BACK, M_SAME, 0},
		{KIND_BUTTON, FOURCC('s','t','r','t'), S_BACK, M_SAME, 0},
		{KIND_DPAD, 0, S_DPAD, M_SAME, 0},
		{KIND_MOVEMENT, 0, S_LEFT_X, M_STICK_AS_MOVEMENT, 0},
	};
	for (size_t i = 0; i < sizeof(by_label) / sizeof(by_label[0]); i++) {
		const Rule &r = by_label[i];
		if (r.kind == kind && (r.label == label || r.label == 0) && !taken(b, r.source, r.mode, r.arg)) {
			out.source = r.source; out.mode = r.mode; out.arg = r.arg;
			return true;
		}
	}
	// Then the next free control of a suitable kind, in this order
	static const Rule by_order[] = {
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
	for (size_t i = 0; i < sizeof(by_order) / sizeof(by_order[0]); i++) {
		const Rule &r = by_order[i];
		if (r.kind == kind && !taken(b, r.source, r.mode, r.arg)) {
			out.source = r.source; out.mode = r.mode; out.arg = r.arg;
			return true;
		}
	}
	return false;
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

// Init(refCon, count, needs, virtual elements, used, creator, sub-creator, reserved, reserved)
uint32 device_init(uint32 toc, Copy &c, const uint32 *a)
{
	Device *d = find_device(c, a[0]);
	if (!d)
		return (uint32)PARAM_ERR;
	const uint32 count = a[1], needs = a[2], virt = a[3], used = a[4];
	glog("guest %#x: Init slot %u: %u needs, application %s/%s, program \"%s\"", toc, a[0], count,
		fourcc(a[5]).c_str(), fourcc(a[6]).c_str(), program_name().c_str());
	d->bindings.clear();
	for (uint32 i = 0; i < count && i < 256; i++) {
		const uint32 n = needs + NEED_SIZE * i;
		const uint32 kind = ReadMacInt32(n + 68), label = ReadMacInt32(n + 72), flags = ReadMacInt32(n + 76);
		const bool was_used = used && ReadMacInt8(used + i);
		Choice ch;
		bool ok = false;
		if (!(was_used && (flags & NEED_NO_MULTI_CONFIG)) && !(flags & (NEED_UTILITY | NEED_NO_AUTO_CONFIG)))
			ok = choose(d->bindings, kind, label, ch);
		glog("  need %u \"%s\" kind %s label %s player %u group %u flags %#x%s -> %s%s", i, pstring(n).c_str(),
			fourcc(kind).c_str(), fourcc(label).c_str(), ReadMacInt8(n + 66), ReadMacInt8(n + 67), flags,
			was_used ? " (used)" : "", ok ? controls[ch.source].name : "-", ok ? mode_name(ch.mode) : "");
		if (!ok)
			continue;
		Binding b;
		b.element = ReadMacInt32(virt + 4 * i);
		b.source = ch.source;
		b.mode = ch.mode;
		b.arg = ch.arg;
		b.last = 0;
		b.pushed = false;
		d->bindings.push_back(b);
		if (used)
			WriteMacInt8(used + i, 1);
	}
	return OS_NO_ERR;
}

// --- Pushing values ---

const double DELTA_PER_SECOND = 8.0;	// Full deflection, in ISp's delta units

void push(uint32 toc, uint32 element, uint32 value)
{
	call_macos3(import(toc, ISP_ELEMENT_PUSH_SIMPLE_DATA), element, value, scratch(toc, SCR_TIME));
}

void push_state(uint32 toc, Device &d, const PadState &s);

void update_device(uint32 toc, Device &d)
{
	const PadState s = read_pad(d.slot);
	if (!s.connected || s.serial != d.serial) {
		// The controller went away. Only the driver's Tickle disposes of the
		// device, and ISp calls it from the program's ISpTickle, which some
		// programs never call: let go of every control now, as a held button
		// would otherwise stay down
		if (!d.released) {
			d.released = true;
			release_device(toc, d);
			glog("guest %#x: slot %d's controller went away; its controls let go", toc, d.slot);
		}
		return;
	}
	push_state(toc, d, s);
}

// A pad that is unplugged lets go of everything: otherwise a button held
// at that moment stays down in the application
void release_device(uint32 toc, Device &d)
{
	PadState s;
	memset(&s, 0, sizeof(s));
	s.connected = true;
	s.serial = d.serial;
	push_state(toc, d, s);
}

void push_state(uint32 toc, Device &d, const PadState &s)
{
	const uint64 now = GetTicks_usec();
	const double dt = d.last_tick_us ? (now - d.last_tick_us) / 1e6 : 0;
	d.last_tick_us = now;
	bool have_time = false;
	for (size_t i = 0; i < d.elements.size(); i++) {
		Element &e = d.elements[i];
		const uint32 v = control_value(s, e.source);
		if (e.pushed && v == e.last)
			continue;
		if (!have_time) {
			call_macos1(import(toc, ISP_UPTIME), scratch(toc, SCR_TIME));	// An 8-byte result, returned through r3
			have_time = true;
			static bool shown = false;
			if (!shown) {
				shown = true;
				glog("guest %#x: ISpUptime gave %08x %08x (zero: not returned through r3)", toc,
					ReadMacInt32(scratch(toc, SCR_TIME)), ReadMacInt32(scratch(toc, SCR_TIME) + 4));
			}
		}
		push(toc, e.ref, v);
		e.last = v;
		e.pushed = true;
	}
	if (!d.active)
		return;
	for (size_t i = 0; i < d.bindings.size(); i++) {
		Binding &b = d.bindings[i];
		uint32 v = control_value(s, b.source);
		switch (b.mode) {
		case M_SAME:
			break;
		case M_TRIGGER_AS_BUTTON:
			v = v >= 0x80000000 ? 1 : 0;
			break;
		case M_PAD_AS_BUTTON: {
			static const SDL_GamepadButton dir[4] = {
				SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT
			};
			v = (s.buttons >> dir[b.arg]) & 1;
			break;
		}
		case M_STICK_AS_DELTA: {
			// Fixed point, 16.16: how far the stick moved the view since the last tick
			const double x = ((double)v - AXIS_MIDDLE) / AXIS_MIDDLE;
			const double delta = x * DELTA_PER_SECOND * dt;
			if (delta == 0)
				continue;
			v = (uint32)(int32)(delta * 65536.0);
			if (!have_time) {
				call_macos1(import(toc, ISP_UPTIME), scratch(toc, SCR_TIME));
				have_time = true;
			}
			push(toc, b.element, v);
			continue;
		}
		case M_STICK_AS_MOVEMENT: {
			const uint32 x = control_value(s, S_LEFT_X), y = control_value(s, S_LEFT_Y);
			const int dx = x > 0xc0000000 ? 1 : (x < 0x40000000 ? -1 : 0);
			const int dy = y > 0xc0000000 ? 1 : (y < 0x40000000 ? -1 : 0);
			static const uint8 table[3][3] = {
				{PAD_UP_LEFT, PAD_UP, PAD_UP_RIGHT}, {PAD_LEFT, PAD_IDLE, PAD_RIGHT}, {PAD_DOWN_LEFT, PAD_DOWN, PAD_DOWN_RIGHT}
			};
			const uint32 dir = table[dy + 1][dx + 1];
			const uint32 key = x ^ (y * 31) ^ (dir << 28);
			if (b.pushed && key == b.last)
				continue;
			if (!have_time) {
				call_macos1(import(toc, ISP_UPTIME), scratch(toc, SCR_TIME));
				have_time = true;
			}
			const uint32 m = scratch(toc, SCR_MOVEMENT);
			WriteMacInt32(m, x);
			WriteMacInt32(m + 4, y);
			WriteMacInt32(m + 8, dir);
			call_macos4(import(toc, ISP_ELEMENT_PUSH_COMPLEX_DATA), b.element, 12, m, scratch(toc, SCR_TIME));
			b.last = key;
			b.pushed = true;
			continue;
		}
		}
		if (b.pushed && v == b.last)
			continue;
		if (!have_time) {
			call_macos1(import(toc, ISP_UPTIME), scratch(toc, SCR_TIME));
			have_time = true;
		}
		push(toc, b.element, v);
		b.last = v;
		b.pushed = true;
	}
}

// --- The device's routines, by selector ---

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

uint32 device_call(uint32 toc, Copy &c, int sel, const uint32 *a)
{
	Device *d = find_device(c, a[0]);
	if (sel != 15 && sel != 16)
		glog("guest %#x: %s slot %u (%#x %#x %#x %#x)", toc, selector_name(sel), a[0], a[1], a[2], a[3], a[4]);
	switch (sel) {
	case 1:		// Init
		return device_init(toc, c, a);
	case 2:		// Stop
		if (d)
			d->bindings.clear();
		return OS_NO_ERR;
	case 3:		// GetSize(refCon, Point *minimum, Point *best): no panel yet
		if (a[1]) WriteMacInt32(a[1], 0);
		if (a[2]) WriteMacInt32(a[2], 0);
		return OS_NO_ERR;
	case 4:		// HandleEvent(refCon, event, Boolean *handled)
		if (a[2]) WriteMacInt8(a[2], 0);
		return OS_NO_ERR;
	case 9:		// GetIcon(refCon, short *id)
		return (uint32)PARAM_ERR;
	case 10:	// GetState(refCon, buffer length, buffer, UInt32 *length): nothing to keep yet
		if (a[3]) WriteMacInt32(a[3], 0);
		return OS_NO_ERR;
	case 12:	// Dirty(refCon, Boolean *dirty)
		if (a[1]) WriteMacInt8(a[1], 0);
		return OS_NO_ERR;
	case 13:	// SetActive(refCon, Boolean active)
		glog("guest %#x: slot %u switched %s by \"%s\"", toc, a[0], (a[1] & 0xff) ? "on" : "off",
			program_name().c_str());
		if (d)
			d->active = (a[1] & 0xff) != 0;
		return OS_NO_ERR;
	case 15:	// Tickle
	case 16:	// InterruptTickle
		if (d)
			update_device(toc, *d);
		return OS_NO_ERR;
	case 18:	// Click(refCon, event): not ours
		return 0;
	default:
		return OS_NO_ERR;
	}
}

// --- The probe: a guest application that checks the whole path ---

uint32 probe_main(uint32 toc);

}	// namespace


/*
 *  Initialisation
 */

void GamepadInit(void)
{
	enabled = PrefsFindBool("gamepad");
	if (!enabled)
		return;
	pad_lock = SDL_CreateMutex();
	// A VM in the background still hears its controllers
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
		glog("host: SDL's gamepad subsystem would not start: %s", SDL_GetError());
		enabled = false;
		return;
	}
	glog("host: gamepads on");
}

void GamepadExit(void)
{
	if (!enabled)
		return;
	virtual_detach();
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].gamepad) {
			SDL_CloseGamepad(pads[i].gamepad);
			pads[i].gamepad = NULL;
			pads[i].connected = false;
		}
	SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
	enabled = false;
}

static uint32 entry_code = 0;

uint32 GamepadEntry(void)
{
	if (!entry_code) {
		entry_code = SheepMem::ReserveProc(4);
		WriteMacInt32(entry_code, NativeOpcode(NATIVE_GAMEPAD));
	}
	return PrefsFindBool("gamepad") ? entry_code : 0;
}

bool GamepadEvent(const SDL_Event *e)
{
	if (!enabled)
		return false;
	switch (e->type) {
	case SDL_EVENT_GAMEPAD_ADDED:
		pad_added(e->gdevice.which);
		return true;
	case SDL_EVENT_GAMEPAD_REMOVED:
		pad_removed(e->gdevice.which);
		return true;
	case SDL_EVENT_GAMEPAD_AXIS_MOTION:
		SDL_LockMutex(pad_lock);
		for (int i = 0; i < MAX_PADS; i++)
			if (pads[i].connected && pads[i].id == e->gaxis.which && e->gaxis.axis < 6)
				pads[i].axis[e->gaxis.axis] = e->gaxis.value;
		SDL_UnlockMutex(pad_lock);
		return true;
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
		SDL_LockMutex(pad_lock);
		for (int i = 0; i < MAX_PADS; i++)
			if (pads[i].connected && pads[i].id == e->gbutton.which && e->gbutton.button < 32) {
				if (e->gbutton.down)
					pads[i].buttons |= 1u << e->gbutton.button;
				else
					pads[i].buttons &= ~(1u << e->gbutton.button);
			}
		SDL_UnlockMutex(pad_lock);
		return true;
	default:
		return false;
	}
}


/*
 *  A stub of the driver (or the probe) was called
 */

static uint32 dispatch(uint32 call, uint32 toc, const uint32 *a);

// Whether a stub has this build's layout (gamepad.h). A stub from another
// build has its imports and data elsewhere, so a refused one gets paramErr
// and nothing else: no call into the guest. Each refusal of a driver's
// initialisation or of the probe is logged, other calls once per data
// section, both to GAMEPAD_LOG and to standard error.
static bool stub_matches(uint32 layout, uint32 call, uint32 toc)
{
	uint32 magic = 0, version = 0;
	if (layout == GAMEPAD_STUB_LAYOUT) {
		const uint32 header = toc + (call == GAMEPAD_PROBE_MAIN ? GAMEPAD_PROBE_STUB_HEADER : GAMEPAD_DATA_STUB_HEADER);
		magic = ReadMacInt32(header);
		version = ReadMacInt32(header + 4);
		if (magic == GAMEPAD_STUB_MAGIC && version == GAMEPAD_STUB_LAYOUT)
			return true;
	}
	static std::set<uint32> told;
	if (call == GAMEPAD_INIT || call == GAMEPAD_PROBE_MAIN || told.insert(toc).second) {
		char header[64] = "";
		if (layout == GAMEPAD_STUB_LAYOUT)
			snprintf(header, sizeof(header), " but its header reads %08x %08x", magic, version);
		char line[320];
		snprintf(line, sizeof(line), "guest %#x: refused the %s (call %u): its stub layout is %u%s; "
			"this build takes layout %u. Use the driver and probe made by tools/gamepad/mkdriver.py at this build's commit",
			toc, call == GAMEPAD_PROBE_MAIN ? "probe" : "driver", call, layout, header, (unsigned)GAMEPAD_STUB_LAYOUT);
		glog("%s", line);
		fprintf(stderr, "gamepad: %s\n", line);
	}
	return false;
}

uint32 GamepadDispatch(uint32 r12, uint32 toc, const uint32 *a, uint32 sp)
{
	const uint32 layout = r12 >> GAMEPAD_STUB_LAYOUT_SHIFT, call = r12 & ((1u << GAMEPAD_STUB_LAYOUT_SHIFT) - 1);
	if (!stub_matches(layout, call, toc))
		return (uint32)PARAM_ERR;
	if (call == GAMEPAD_PROBE_MAIN)
		return probe_main(toc);
	if (call >= GAMEPAD_CALL_COUNT)
		return (uint32)PARAM_ERR;

	// The guest code we call can be interrupted, and ISp tickles drivers
	// from interrupts: a tickle that finds us busy waits for the next
	static int depth = 0;
	const bool tickle = call == GAMEPAD_TICKLE || call == GAMEPAD_SELECTOR_1 + 14 || call == GAMEPAD_SELECTOR_1 + 15;
	if (tickle && depth > 0)
		return 0;
	depth++;
	const uint32 r = dispatch(call, toc, a);
	depth--;
	return r;
}

static uint32 dispatch(uint32 call, uint32 toc, const uint32 *a)
{
	Copy &c = copies[toc];
	c.calls[call]++;
	switch (call) {
	case GAMEPAD_INIT:
		c = Copy();
		glog("guest %#x: driver loaded (connection %#x), program \"%s\"", toc, a[0] ? ReadMacInt32(a[0] + 4) : 0,
			program_name().c_str());
		return OS_NO_ERR;
	case GAMEPAD_TERM:
		glog("guest %#x: driver unloaded", toc);
		copies.erase(toc);
		return 0;
	case GAMEPAD_CHECK_CONFIGURATION:
		// (Boolean *valid): our devices are whatever SDL has
		glog("guest %#x: CheckConfiguration (%#x)", toc, a[0]);
		if (a[0]) WriteMacInt8(a[0], 1);
		return OS_NO_ERR;
	case GAMEPAD_FIND_AND_LOAD_DEVICES:
		// (Boolean *keep loaded)
		// ISpGetVersion returns a NumVersion, and so, as every structure
		// result, through a pointer in r3
		call_macos1(import(toc, ISP_GET_VERSION), scratch(toc, SCR_OUT));
		glog("guest %#x: FindAndLoadDevices (%#x), ISp version %08x, program \"%s\"", toc, a[0],
			ReadMacInt32(scratch(toc, SCR_OUT)), program_name().c_str());
		c.loaded = true;
		sync_devices(toc, c);
		if (a[0]) WriteMacInt8(a[0], 1);
		return OS_NO_ERR;
	case GAMEPAD_DISPOSE_DEVICES: {
		glog("guest %#x: DisposeDevices, program \"%s\"", toc, program_name().c_str());
		std::vector<Device> gone;
		gone.swap(c.devices);
		c.loaded = false;
		for (size_t i = 0; i < gone.size(); i++)
			dispose_device(toc, gone[i]);
		return OS_NO_ERR;
	}
	case GAMEPAD_TICKLE:
		if (c.calls[call] == 1)
			glog("guest %#x: first driver Tickle", toc);
		if (c.loaded)
			sync_devices(toc, c);
		for (size_t i = 0; i < c.devices.size(); i++)
			update_device(toc, c.devices[i]);
		return 0;
	case GAMEPAD_METAHANDLER: {
		// (refCon, selector) -> the routine's TVECT, or nil
		const uint32 sel = a[1];
		if (!c.selectors_seen[sel]) {
			c.selectors_seen[sel] = true;
			glog("guest %#x: metahandler asked for %u (%s)", toc, sel, selector_name(sel));
		}
		return sel >= 1 && sel <= 18 ? call_tvect(toc, GAMEPAD_SELECTOR_1 + sel - 1) : 0;
	}
	default: {
		const int sel = call - GAMEPAD_SELECTOR_1 + 1;
		if ((sel == 15 || sel == 16) && c.calls[call] == 1)
			glog("guest %#x: first %s", toc, selector_name(sel));
		return device_call(toc, c, sel, a);
	}
	}
}


/*
 *  testctl's "pad" command
 */

std::string GamepadTestCommand(const char *args)
{
	if (!enabled)
		return "err gamepad is off";
	char what[16] = "";
	int n = 0, value = 0;
	const int got = sscanf(args, "%15s %d %d", what, &n, &value);
	std::string err;
	if (got >= 1 && !strcmp(what, "attach"))
		return virtual_attach(err) ? "ok" : "err " + err;
	if (got >= 1 && !strcmp(what, "detach")) {
		virtual_detach();
		return "ok";
	}
	if (got == 3 && !strcmp(what, "axis"))
		return virtual_axis(n, value) ? "ok" : "err no virtual gamepad, or no such axis";
	if (got == 3 && !strcmp(what, "button"))
		return virtual_button(n, value != 0) ? "ok" : "err no virtual gamepad, or no such button";
	return "err usage: pad attach|detach | pad axis N VALUE | pad button N 0|1";
}


/*
 *  The probe application (tools/gamepad/mkdriver.py)
 *
 *  Opened by hand, it lists InputSprocket's devices and shows the values of
 *  our devices' elements, as ISp reads them, in a window until a key,
 *  File > Quit or the close box quits it. With GAMEPAD_PROBE=test
 *  in the emulator's environment it runs a scripted check instead, with a
 *  virtual controller of its own, and writes PASS or FAIL to GAMEPAD_LOG.
 */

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
static_assert(P_IMPORT_COUNT == GAMEPAD_PROBE_IMPORT_COUNT, "gamepad.h counts the probe's imports");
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
static_assert(PS_END <= GAMEPAD_PROBE_SCRATCH_SIZE, "the probe's scratch room is too small");

uint32 p_import(uint32 toc, int which)
{
	return ReadMacInt32(toc + GAMEPAD_PROBE_IMPORTS + 4 * which);
}

void p_delay(uint32 toc, int ticks)
{
	call_macos2(p_import(toc, P_DELAY), ticks, toc + GAMEPAD_PROBE_SCRATCH + PS_DELAY);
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

// The list of devices, written to the log
std::vector<ProbeDevice> probe_devices(uint32 toc)
{
	const uint32 s = toc + GAMEPAD_PROBE_SCRATCH;
	const uint32 count_p = s + PS_COUNT, devices = s + PS_DEVICES, list_p = s + PS_LIST, elements = s + PS_ELEMENTS;
	const uint32 info = s + PS_INFO, def = s + PS_DEFINITION;
	std::vector<ProbeDevice> out;
	WriteMacInt32(count_p, 0);
	const int16 e = (int16)call_macos3(p_import(toc, P_ISP_DEVICES_EXTRACT), 16, count_p, devices);
	const uint32 ndev = ReadMacInt32(count_p);
	glog("probe: %u devices (%d)", ndev, e);
	for (uint32 i = 0; i < ndev && i < 16; i++) {
		ProbeDevice d;
		d.ref = ReadMacInt32(devices + 4 * i);
		Mac_memset(def, 0, DEVICE_DEF_SIZE);
		call_macos3(p_import(toc, P_ISP_DEVICE_GET_DEFINITION), d.ref, DEVICE_DEF_SIZE, def);
		d.name = pstring(def);
		d.cls = ReadMacInt32(def + 64);
		d.identifier = ReadMacInt32(def + 68);
		glog("probe:  device %#x \"%s\" class %s identifier %s", d.ref, d.name.c_str(), fourcc(d.cls).c_str(),
			fourcc(d.identifier).c_str());
		if (d.identifier == OUR_IDENTIFIER) {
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
		out.push_back(d);
	}
	return out;
}

// --- Live: the window ---

const int LIVE_LINE = 12, LIVE_MARGIN = 8, LIVE_COLUMN = 220;
const int LIVE_COLUMNS = 2;				// Of our devices shown
const int LIVE_LISTED = 8;				// Devices listed
const int LIVE_ROWS = 3 + LIVE_LISTED + 2 + S_COUNT;
const int LIVE_WIDTH = LIVE_COLUMNS * LIVE_COLUMN + LIVE_MARGIN, LIVE_HEIGHT = LIVE_ROWS * LIVE_LINE + LIVE_MARGIN;

struct Live {
	uint32 toc, s, window;
	std::vector<ProbeDevice> devices;
	std::vector<uint32> refs;			// ISp's list, to see it change
};

std::string live_value(uint32 kind, uint32 label, uint32 v)
{
	char s[48];
	if (kind == KIND_AXIS && (label == FOURCC('x','a','x','i') || label == FOURCC('y','a','x','i') ||
			label == FOURCC('r','x','a','x') || label == FOURCC('r','y','a','x')))	// A stick: middle at rest
		snprintf(s, sizeof(s), "%+4d%%  %08x", (int)(((int64)v - (int64)AXIS_MIDDLE) * 100 / (int64)AXIS_MIDDLE), v);
	else if (kind == KIND_AXIS)
		snprintf(s, sizeof(s), "%4d%%  %08x", (int)((uint64)v * 100 / 0xffffffffull), v);
	else if (kind == KIND_DPAD) {
		static const char *dirs[9] = {"idle", "left", "up-left", "up", "up-right", "right", "down-right", "down", "down-left"};
		snprintf(s, sizeof(s), "%s (%u)", v < 9 ? dirs[v] : "?", v);
	} else if (kind == KIND_BUTTON)
		snprintf(s, sizeof(s), "%s", v ? "down" : "up");
	else
		snprintf(s, sizeof(s), "%08x", v);
	return s;
}

int live_y(int row)
{
	return LIVE_MARGIN + 10 + row * LIVE_LINE;
}

void live_text(Live &l, int column, int row, const std::string &text)
{
	const int x = LIVE_MARGIN + column * LIVE_COLUMN, y = live_y(row);
	const uint32 r = l.s + PS_RECT;
	WriteMacInt16(r, y - 10);
	WriteMacInt16(r + 2, x);
	WriteMacInt16(r + 4, y + 2);
	WriteMacInt16(r + 6, x + LIVE_COLUMN);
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
	snprintf(s, sizeof(s), "%-19.19s %s", d.names[k].c_str(), live_value(d.kinds[k], d.labels[k], d.values[k]).c_str());
	return s;
}

void live_draw_all(Live &l)
{
	const uint32 r = l.s + PS_RECT;
	WriteMacInt16(r, 0);
	WriteMacInt16(r + 2, 0);
	WriteMacInt16(r + 4, LIVE_HEIGHT);
	WriteMacInt16(r + 6, LIVE_WIDTH);
	call_macos1(p_import(l.toc, P_ERASE_RECT), r);
	live_text(l, 0, 0, "Any key, File > Quit or the close box quits.");
	int ours = 0;
	for (size_t i = 0; i < l.devices.size(); i++)
		ours += l.devices[i].identifier == OUR_IDENTIFIER;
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
	if (!ours)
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
	const uint32 value_p = l.s + PS_VALUE;
	const int top = live_first_row(l);
	int column = 0, n = 0;
	for (size_t i = 0; i < l.devices.size(); i++) {
		ProbeDevice &d = l.devices[i];
		if (d.identifier != OUR_IDENTIFIER)
			continue;
		n++;
		std::string changed;
		for (size_t k = 0; k < d.elements.size(); k++) {
			WriteMacInt32(value_p, 0);
			call_macos2(p_import(l.toc, P_ISP_ELEMENT_GET_SIMPLE_STATE), d.elements[k], value_p);
			const uint32 v = ReadMacInt32(value_p);
			if (d.read[k] && v == d.values[k])
				continue;
			d.values[k] = v;
			d.read[k] = true;
			if (column < LIVE_COLUMNS && (int)k < S_COUNT)
				live_text(l, column, top + 1 + (int)k, live_element(d, k));
			changed += changed.empty() ? "" : ", ";
			changed += d.names[k] + " " + live_value(d.kinds[k], d.labels[k], v);
		}
		if (!changed.empty())
			glog("probe: controller %d: %s", n, changed.c_str());
		column++;
	}
}

// Whether ISp's list of devices changed
bool live_devices_changed(Live &l)
{
	const uint32 count_p = l.s + PS_COUNT, devices = l.s + PS_DEVICES;
	WriteMacInt32(count_p, 0);
	call_macos3(p_import(l.toc, P_ISP_DEVICES_EXTRACT), 16, count_p, devices);
	std::vector<uint32> refs;
	for (uint32 i = 0; i < ReadMacInt32(count_p) && i < 16; i++)
		refs.push_back(ReadMacInt32(devices + 4 * i));
	if (refs == l.refs)
		return false;
	l.refs = refs;
	return true;
}

uint32 probe_live(uint32 toc)
{
	Live l;
	l.toc = toc;
	l.s = toc + GAMEPAD_PROBE_SCRATCH;
	int16 e = (int16)call_macos(p_import(toc, P_ISP_STARTUP));
	glog("probe: live view; ISpStartup %d", e);

	// Below the menu bar, with a title bar and a close box. Room for every
	// button a controller may have is more than a 640 by 480 screen holds:
	// the window stops at the screen's foot (qd.screenBits.bounds.bottom)
	const uint32 r = l.s + PS_RECT, title = l.s + PS_TEXT;
	const int screen_bottom = (int16)ReadMacInt16(toc + GAMEPAD_PROBE_QD + 90);
	int bottom = 60 + LIVE_HEIGHT;
	if (screen_bottom > 200 && bottom > screen_bottom - 4)
		bottom = screen_bottom - 4;
	WriteMacInt16(r, 60);
	WriteMacInt16(r + 2, 40);
	WriteMacInt16(r + 4, bottom);
	WriteMacInt16(r + 6, 40 + LIVE_WIDTH);
	write_pstring(title, "Gamepad Probe", 63);
	const uint32 NO_GROW_DOC_PROC = 4, IN_FRONT = 0xffffffff;
	l.window = call_macos8(p_import(toc, P_NEW_CWINDOW), 0, r, title, 1, NO_GROW_DOC_PROC, IN_FRONT, 1, 0);
	if (!l.window) {
		glog("probe: no window");
		call_macos(p_import(toc, P_ISP_SHUTDOWN));
		return 0;
	}
	const uint32 MONACO = 4;
	call_macos1(p_import(toc, P_SET_PORT), l.window);
	call_macos1(p_import(toc, P_TEXT_FONT), MONACO);
	call_macos1(p_import(toc, P_TEXT_SIZE), 9);
	const uint32 bounds = l.s + PS_BOUNDS;
	WriteMacInt16(bounds, -32000);
	WriteMacInt16(bounds + 2, -32000);
	WriteMacInt16(bounds + 4, 32000);
	WriteMacInt16(bounds + 6, 32000);

	// File > Quit. Shut Down quits an application that takes no Apple
	// events by choosing that item for it, so without it Shut Down stalls
	const uint32 FILE_MENU = 128, QUIT_ITEM = 1;
	write_pstring(l.s + PS_MENU_TITLE, "File", 15);
	write_pstring(l.s + PS_MENU_ITEM, "Quit/Q", 15);
	const uint32 menu = call_macos2(p_import(toc, P_NEW_MENU), FILE_MENU, l.s + PS_MENU_TITLE);
	if (menu) {
		call_macos2(p_import(toc, P_APPEND_MENU), menu, l.s + PS_MENU_ITEM);
		call_macos2(p_import(toc, P_INSERT_MENU), menu, 0);
		call_macos(p_import(toc, P_DRAW_MENU_BAR));
	} else
		glog("probe: no menu");

	const uint32 ev = l.s + PS_EVENT, which = l.s + PS_WINDOW;
	enum { NULL_EVENT = 0, MOUSE_DOWN = 1, KEY_DOWN = 3, UPDATE_EVT = 6 };
	enum { IN_MENU_BAR = 1, IN_DRAG = 4, IN_GO_AWAY = 6 };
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

		if (!(call_macos4(p_import(toc, P_WAIT_NEXT_EVENT), EVERY_EVENT, ev, SLEEP_TICKS, 0) & 0xff))
			continue;
		const uint32 message = ReadMacInt32(ev + 2), where = ReadMacInt32(ev + 10);
		const int what = ReadMacInt16(ev);
		switch (what) {
		case KEY_DOWN:
			quit = true;
			glog("probe: key %#x", message & 0xffff);
			break;
		case MOUSE_DOWN: {
			WriteMacInt32(which, 0);
			const int16 part = (int16)call_macos2(p_import(toc, P_FIND_WINDOW), where, which);
			uint32 choice = 0;
			if (part == IN_MENU_BAR) {
				choice = call_macos1(p_import(toc, P_MENU_SELECT), where);
				call_macos1(p_import(toc, P_HILITE_MENU), 0);
				quit = choice == (FILE_MENU << 16 | QUIT_ITEM);
			} else if (part == IN_DRAG && ReadMacInt32(which) == l.window)
				call_macos3(p_import(toc, P_DRAG_WINDOW), l.window, where, bounds);
			else if (part == IN_GO_AWAY && ReadMacInt32(which) == l.window)
				quit = (call_macos2(p_import(toc, P_TRACK_GO_AWAY), l.window, where) & 0xff) != 0;
			glog("probe: click, part %d, menu choice %08x", part, choice);
			break;
		}
		case UPDATE_EVT:
			if (message == l.window) {
				call_macos1(p_import(toc, P_SET_PORT), l.window);
				call_macos1(p_import(toc, P_BEGIN_UPDATE), l.window);
				live_draw_all(l);
				call_macos1(p_import(toc, P_END_UPDATE), l.window);
			}
			break;
		default:
			if (what != NULL_EVENT)
				glog("probe: event %d, message %08x", what, message);
			break;
		}
	}
	call_macos1(p_import(toc, P_DISPOSE_WINDOW), l.window);
	call_macos(p_import(toc, P_ISP_SHUTDOWN));
	glog("probe: live view closed");
	return 0;
}

// --- The scripted check ---

struct Step {
	const char *what;
	int axis, axis_value;			// -1: none
	int button, down;				// -1: none
	uint32 expect[5];
};

uint32 probe_test(uint32 toc);

uint32 probe_main(uint32 toc)
{
	glog("probe: started (data at %#x)", toc);
	call_macos1(p_import(toc, P_INIT_GRAF), toc + GAMEPAD_PROBE_QD + 202);	// &qd.thePort
	call_macos(p_import(toc, P_INIT_FONTS));
	call_macos(p_import(toc, P_INIT_WINDOWS));
	call_macos(p_import(toc, P_INIT_MENUS));
	call_macos(p_import(toc, P_TE_INIT));
	call_macos1(p_import(toc, P_INIT_DIALOGS), 0);
	call_macos(p_import(toc, P_INIT_CURSOR));

	if (!enabled) {
		glog("probe: FAIL, gamepad is off");
		return 0;
	}
	const char *mode = getenv("GAMEPAD_PROBE");
	if (mode && !strcmp(mode, "test"))
		return probe_test(toc);
	return probe_live(toc);
}

uint32 probe_test(uint32 toc)
{
	std::string err;
	if (!virtual_attach(err)) {
		glog("probe: FAIL, no virtual gamepad: %s", err.c_str());
		return 0;
	}
	// Wait for SDL's thread to see it. Host controllers already there
	// (others) are listed too, and stay through the unplugging below.
	bool seen = false;
	int others = 0;
	for (int i = 0; i < 120 && !seen; i++) {
		others = 0;
		SDL_LockMutex(pad_lock);
		for (int k = 0; k < MAX_PADS; k++) {
			if (pads[k].connected && pads[k].id == virtual_id)
				seen = true;
			else if (pads[k].connected)
				others++;
		}
		SDL_UnlockMutex(pad_lock);
		if (!seen)
			p_delay(toc, 1);
	}
	glog("probe: virtual gamepad %s; %d other controllers", seen ? "seen" : "NOT seen by the event thread", others);

	const uint32 s = toc + GAMEPAD_PROBE_SCRATCH;
	const uint32 count_p = s + PS_COUNT, devices = s + PS_DEVICES, needs = s + PS_NEEDS, virt = s + PS_VIRTUAL;
	const uint32 value_p = s + PS_VALUE, def = s + PS_DEFINITION;

	call_macos1(p_import(toc, P_ISP_GET_VERSION), count_p);	// A NumVersion, through a pointer in r3
	glog("probe: ISp version %08x", ReadMacInt32(count_p));
	int16 e = (int16)call_macos(p_import(toc, P_ISP_STARTUP));
	glog("probe: ISpStartup %d", e);

	const std::vector<ProbeDevice> listed = probe_devices(toc);
	int ours = 0;
	for (size_t i = 0; i < listed.size(); i++)
		ours += listed[i].identifier == OUR_IDENTIFIER;

	// An application's needs: two axes, two buttons and a pad
	static const struct { const char *name; uint32 kind; uint32 label; } need_list[5] = {
		{"Turn", KIND_AXIS, FOURCC('x','a','x','i')},
		{"Move", KIND_AXIS, FOURCC('y','a','x','i')},
		{"Fire", KIND_BUTTON, FOURCC('f','i','r','e')},
		{"Jump", KIND_BUTTON, FOURCC('n','o','n','e')},
		{"Look", KIND_DPAD, FOURCC('p','o','v','h')},
	};
	Mac_memset(needs, 0, NEED_SIZE * 5);
	for (int i = 0; i < 5; i++) {
		const uint32 n = needs + NEED_SIZE * i;
		write_pstring(n, need_list[i].name, 63);
		WriteMacInt32(n + 68, need_list[i].kind);
		WriteMacInt32(n + 72, need_list[i].label);
	}
	e = (int16)call_macos4(p_import(toc, P_ISP_ELEMENT_NEW_VIRTUAL_FROM_NEEDS), 5, needs, virt, 0);
	glog("probe: ISpElement_NewVirtualFromNeeds %d", e);
	e = (int16)call_macos8(p_import(toc, P_ISP_INIT), 5, needs, virt, FOURCC('S','R','p','b'), FOURCC('S','R','p','b'), 0, 0, 0);
	glog("probe: ISpInit %d", e);
	e = (int16)call_macos1(p_import(toc, P_ISP_DEVICES_ACTIVATE_CLASS), CLASS_GAMEPAD);
	glog("probe: ISpDevices_ActivateClass %d", e);

	const uint32 MID = AXIS_MIDDLE;
	const Step steps[] = {
		{"rest", -1, 0, -1, 0, {MID, MID, 0, 0, PAD_IDLE}},
		{"left stick right", SDL_GAMEPAD_AXIS_LEFTX, 32767, -1, 0, {0xffffffff, MID, 0, 0, PAD_IDLE}},
		{"left stick up", SDL_GAMEPAD_AXIS_LEFTY, -32768, -1, 0, {0xffffffff, 0, 0, 0, PAD_IDLE}},
		{"south down", -1, 0, SDL_GAMEPAD_BUTTON_SOUTH, 1, {0xffffffff, 0, 1, 0, PAD_IDLE}},
		{"east down", -1, 0, SDL_GAMEPAD_BUTTON_EAST, 1, {0xffffffff, 0, 1, 1, PAD_IDLE}},
		{"pad up", -1, 0, SDL_GAMEPAD_BUTTON_DPAD_UP, 1, {0xffffffff, 0, 1, 1, PAD_UP}},
	};
	int failures = 0;
	for (size_t k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
		const Step &st = steps[k];
		if (st.axis >= 0) virtual_axis(st.axis, st.axis_value);
		if (st.button >= 0) virtual_button(st.button, st.down != 0);
		p_delay(toc, 10);
		call_macos(p_import(toc, P_ISP_TICKLE));
		uint32 got[5];
		bool ok = true;
		for (int i = 0; i < 5; i++) {
			WriteMacInt32(value_p, 0xdeadbeef);
			call_macos2(p_import(toc, P_ISP_ELEMENT_GET_SIMPLE_STATE), ReadMacInt32(virt + 4 * i), value_p);
			got[i] = ReadMacInt32(value_p);
			if (got[i] != st.expect[i])
				ok = false;
		}
		failures += !ok;
		glog("probe: %-16s %s  turn %#010x move %#010x fire %u jump %u look %u", st.what, ok ? "ok  " : "FAIL",
			got[0], got[1], got[2], got[3], got[4]);
	}
	virtual_axis(SDL_GAMEPAD_AXIS_LEFTX, 0);
	virtual_axis(SDL_GAMEPAD_AXIS_LEFTY, 0);
	virtual_button(SDL_GAMEPAD_BUTTON_SOUTH, false);
	virtual_button(SDL_GAMEPAD_BUTTON_EAST, false);
	virtual_button(SDL_GAMEPAD_BUTTON_DPAD_UP, false);

	// The buttons only some controllers have: the test pad has Misc 1 and
	// Misc 2, which follow the 18 in its device's list, and no paddles or
	// touchpad. No need takes them, so read the device's own elements.
	const ProbeDevice *mine = NULL;
	for (size_t i = 0; i < listed.size(); i++)
		if (listed[i].identifier == OUR_IDENTIFIER && listed[i].name == VIRTUAL_NAME)
			mine = &listed[i];
	const size_t want_elements = S_STANDARD + 2;
	const bool count_ok = mine && mine->elements.size() == want_elements;
	glog("probe: extra buttons   %s  %d elements on the test pad's device (%d expected)", count_ok ? "ok  " : "FAIL",
		mine ? (int)mine->elements.size() : -1, (int)want_elements);
	failures += !count_ok;
	static const struct { const char *name; int button; } extra[2] = {
		{"Misc 1", SDL_GAMEPAD_BUTTON_MISC1}, {"Misc 2", SDL_GAMEPAD_BUTTON_MISC2}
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
			p_delay(toc, 10);
			call_macos(p_import(toc, P_ISP_TICKLE));
			WriteMacInt32(value_p, 0xdeadbeef);
			if (element)
				call_macos2(p_import(toc, P_ISP_ELEMENT_GET_SIMPLE_STATE), element, value_p);
			v[phase] = ReadMacInt32(value_p);
		}
		const bool ok = element && v[0] == 0 && v[1] == 1 && v[2] == 0;
		glog("probe: %-16s %s  element %#x reads %u, %u when pressed, %u when let go", extra[x].name, ok ? "ok  " : "FAIL",
			element, v[0], v[1], v[2]);
		failures += !ok;
	}

	// Unplug the pad and plug it in again while the application runs, as
	// people do: ISp should drop the device and then list it again
	auto count_ours = [&]() {
		WriteMacInt32(count_p, 0);
		call_macos3(p_import(toc, P_ISP_DEVICES_EXTRACT), 16, count_p, devices);
		int n = 0;
		for (uint32 i = 0; i < ReadMacInt32(count_p) && i < 16; i++) {
			Mac_memset(def, 0, DEVICE_DEF_SIZE);
			call_macos3(p_import(toc, P_ISP_DEVICE_GET_DEFINITION), ReadMacInt32(devices + 4 * i), DEVICE_DEF_SIZE, def);
			n += ReadMacInt32(def + 68) == OUR_IDENTIFIER;
		}
		return n;
	};
	auto wait_for = [&](int want) {
		int n = -1;
		for (int i = 0; i < 60 && n != want; i++) {
			p_delay(toc, 1);
			call_macos(p_import(toc, P_ISP_TICKLE));
			n = count_ours();
		}
		return n;
	};
	auto read_need = [&](int i) {
		WriteMacInt32(value_p, 0xdeadbeef);
		call_macos2(p_import(toc, P_ISP_ELEMENT_GET_SIMPLE_STATE), ReadMacInt32(virt + 4 * i), value_p);
		return ReadMacInt32(value_p);
	};
	virtual_button(SDL_GAMEPAD_BUTTON_SOUTH, true);	// Held as the pad is pulled out
	p_delay(toc, 10);
	call_macos(p_import(toc, P_ISP_TICKLE));
	const uint32 held = read_need(2);
	virtual_detach();
	const int unplugged = wait_for(others);
	const uint32 let_go = read_need(2);
	const bool unplug_ok = unplugged == others && held == 1 && let_go == 0;
	glog("probe: unplugged       %s  %d of our devices listed (%d expected), Fire %u then %u",
		unplug_ok ? "ok  " : "FAIL", unplugged, others, held, let_go);
	failures += !unplug_ok;
	if (!virtual_attach(err))
		glog("probe: no virtual gamepad again: %s", err.c_str());
	const int replugged = wait_for(others + 1);
	glog("probe: plugged in      %s  %d of our devices listed (%d expected)", replugged == others + 1 ? "ok  " : "FAIL",
		replugged, others + 1);
	failures += replugged != others + 1;

	// Whether ISp gives the new device the application's needs is ISp's
	// business; note what happens
	virtual_button(SDL_GAMEPAD_BUTTON_SOUTH, true);
	p_delay(toc, 10);
	call_macos(p_import(toc, P_ISP_TICKLE));
	glog("probe: after plugging in, south reads %u on the Fire need (1: the needs followed the device)", read_need(2));
	virtual_button(SDL_GAMEPAD_BUTTON_SOUTH, false);

	call_macos(p_import(toc, P_ISP_STOP));
	call_macos2(p_import(toc, P_ISP_ELEMENT_DISPOSE_VIRTUAL), 5, virt);
	call_macos(p_import(toc, P_ISP_SHUTDOWN));
	virtual_detach();
	glog("probe: %s (%d of our devices, %d expected; %d failed steps)", ours == others + 1 && failures == 0 ? "PASS" : "FAIL",
		ours, others + 1, failures);
	return 0;
}

}	// namespace

#endif	// GAMEPAD_HAVE_SDL3
