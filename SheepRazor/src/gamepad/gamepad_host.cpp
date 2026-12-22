/*
 *  gamepad_host.cpp - The host's game controllers, through SDL 3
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
 *  Each SDL gamepad takes one of four slots. SDL's event thread keeps a
 *  snapshot of every slot's controller under a lock; the guest side
 *  (gamepad.cpp) reads it through gamepad_host.h. Also here: the virtual
 *  controller for tests, and testctl's "pad" command that moves it.
 */

#include "sysdeps.h"
#include "prefs.h"
#include "gamepad.h"
#include "gamepad_host.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

// Follow the build's own choice of SDL (USE_SDL3, from configure or the
// Xcode project), not whichever headers are installed: an SDL2 build on a
// machine that also has SDL3's headers links no SDL3 library.
#if defined(USE_SDL3)
#include "my_sdl.h"
#define GAMEPAD_HAVE_SDL3 1
#endif

#ifndef GAMEPAD_HAVE_SDL3

// Builds without SDL3 have no game controllers for the guest

namespace gamepad {

const char VIRTUAL_NAME[] = "";

void glog(const char *, ...) {}
bool host_supported(void) { return false; }
bool host_enabled(void) { return false; }
PadState host_read_pad(int) { return PadState(); }
bool host_pad_info(int, PadInfo &) { return false; }
bool virtual_attach(std::string &err) { err = "this build has no gamepad support"; return false; }
void virtual_detach(void) {}
bool virtual_axis(int, int) { return false; }
bool virtual_button(int, bool) { return false; }
bool virtual_seen(int &others) { others = 0; return false; }

}	// namespace gamepad

void GamepadInit(void) {}
void GamepadExit(void) {}
bool GamepadEvent(const SDL_Event *) { return false; }
std::string GamepadTestCommand(const char *) { return "err this build has no gamepad support"; }

#else

// The model numbers the host's axes and buttons as SDL 3 does
#define SAME_AS_SDL(ours, sdl) static_assert((int)gamepad::ours == (int)sdl, #ours " is not " #sdl)
SAME_AS_SDL(AXIS_LEFT_X, SDL_GAMEPAD_AXIS_LEFTX);
SAME_AS_SDL(AXIS_LEFT_Y, SDL_GAMEPAD_AXIS_LEFTY);
SAME_AS_SDL(AXIS_RIGHT_X, SDL_GAMEPAD_AXIS_RIGHTX);
SAME_AS_SDL(AXIS_RIGHT_Y, SDL_GAMEPAD_AXIS_RIGHTY);
SAME_AS_SDL(AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
SAME_AS_SDL(AXIS_RIGHT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
SAME_AS_SDL(AXIS_COUNT, SDL_GAMEPAD_AXIS_COUNT);
SAME_AS_SDL(BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_SOUTH);
SAME_AS_SDL(BUTTON_EAST, SDL_GAMEPAD_BUTTON_EAST);
SAME_AS_SDL(BUTTON_WEST, SDL_GAMEPAD_BUTTON_WEST);
SAME_AS_SDL(BUTTON_NORTH, SDL_GAMEPAD_BUTTON_NORTH);
SAME_AS_SDL(BUTTON_BACK, SDL_GAMEPAD_BUTTON_BACK);
SAME_AS_SDL(BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_GUIDE);
SAME_AS_SDL(BUTTON_START, SDL_GAMEPAD_BUTTON_START);
SAME_AS_SDL(BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_LEFT_STICK);
SAME_AS_SDL(BUTTON_RIGHT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
SAME_AS_SDL(BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
SAME_AS_SDL(BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
SAME_AS_SDL(BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_UP);
SAME_AS_SDL(BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
SAME_AS_SDL(BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
SAME_AS_SDL(BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
SAME_AS_SDL(BUTTON_MISC1, SDL_GAMEPAD_BUTTON_MISC1);
SAME_AS_SDL(BUTTON_RIGHT_PADDLE1, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1);
SAME_AS_SDL(BUTTON_LEFT_PADDLE1, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1);
SAME_AS_SDL(BUTTON_RIGHT_PADDLE2, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2);
SAME_AS_SDL(BUTTON_LEFT_PADDLE2, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2);
SAME_AS_SDL(BUTTON_TOUCHPAD, SDL_GAMEPAD_BUTTON_TOUCHPAD);
SAME_AS_SDL(BUTTON_MISC2, SDL_GAMEPAD_BUTTON_MISC2);
SAME_AS_SDL(BUTTON_MISC3, SDL_GAMEPAD_BUTTON_MISC3);
SAME_AS_SDL(BUTTON_MISC4, SDL_GAMEPAD_BUTTON_MISC4);
SAME_AS_SDL(BUTTON_MISC5, SDL_GAMEPAD_BUTTON_MISC5);
SAME_AS_SDL(BUTTON_MISC6, SDL_GAMEPAD_BUTTON_MISC6);
#undef SAME_AS_SDL

namespace gamepad {

// --- Log (GAMEPAD_LOG=FILE) ---

static FILE *log_file = NULL;
static bool log_checked = false;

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

namespace {

// --- The snapshot, written by SDL's event thread ---

struct HostPad {
	bool connected;
	SDL_JoystickID id;
	SDL_Gamepad *gamepad;			// Event thread only
	std::string name;
	std::string control_names[S_COUNT];
	uint32 has;						// Bit per Source: the controls it has
	uint32 permanent_id;
	int16 axis[AXIS_COUNT];
	uint32 buttons;					// Bit per SDL gamepad button
	uint32 serial;					// Counts connections, so a slot's new controller is seen as new
	GamepadIdentity ident;			// To tell a controller that SDL lists twice
};

HostPad pads[MAX_PADS];
SDL_Mutex *pad_lock = NULL;
uint32 next_serial = 1;
bool enabled = false;

// The connected controller with this id, or NULL. Call with the lock held.
HostPad *connected_pad(SDL_JoystickID id)
{
	for (int i = 0; i < MAX_PADS; i++)
		if (pads[i].connected && pads[i].id == id)
			return &pads[i];
	return NULL;
}

// The slots as the model's rules see them. Call with the lock held.
void view_slots(SlotView view[MAX_PADS])
{
	for (int i = 0; i < MAX_PADS; i++) {
		view[i].connected = pads[i].connected;
		view[i].id = pads[i].id;
		view[i].ident = pads[i].ident;
	}
}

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

// Whether the new controller is only the MFi twin of one already kept;
// says so in the log
bool is_twin_of_kept(SDL_JoystickID id, const GamepadIdentity &me)
{
	SlotView view[MAX_PADS];
	SDL_LockMutex(pad_lock);
	view_slots(view);
	const int kept = kept_twin_of(view, me);
	const SDL_JoystickID twin = kept >= 0 ? pads[kept].id : 0;
	const std::string twin_name = kept >= 0 ? pads[kept].name : "";
	SDL_UnlockMutex(pad_lock);
	if (kept < 0)
		return false;
	glog("host: gamepad %u dropped: the same controller as gamepad %u \"%s\"", (unsigned)id,
		(unsigned)twin, twin_name.c_str());
	return true;
}

// Empties the slots of the new controller's MFi twins. Their SDL gamepads
// go into twins, to close once the lock is let go; returns how many. Call
// with the lock held.
int drop_twins(const SlotPlan &plan, SDL_JoystickID id, const GamepadIdentity &me, SDL_Gamepad *twins[MAX_PADS])
{
	int count = 0;
	for (int i = 0; i < MAX_PADS; i++)
		if (plan.drop[i]) {
			glog("host: gamepad %u dropped from slot %d: the same controller as gamepad %u \"%s\"",
				(unsigned)pads[i].id, i, (unsigned)id, me.name.c_str());
			pads[i].connected = false;
			twins[count++] = pads[i].gamepad;
			pads[i].gamepad = NULL;
		}
	return count;
}

// Puts an opened controller into a slot, with its state as it is now. Call
// with the lock held.
void fill_slot(int slot, SDL_JoystickID id, SDL_Gamepad *gp, const GamepadIdentity &me)
{
	HostPad &p = pads[slot];
	p.connected = true;
	p.id = id;
	p.gamepad = gp;
	const char *name = SDL_GetGamepadName(gp);
	p.name = name ? name : "Gamepad";
	for (int i = 0; i < S_COUNT; i++)
		p.control_names[i] = (i >= S_SOUTH && i <= S_NORTH) ? face_name(gp, (Source)i) : controls[i].name;
	p.has = standard_controls();
	for (int i = S_STANDARD; i < S_COUNT; i++)
		if (SDL_GamepadHasButton(gp, (SDL_GamepadButton)controls[i].host))
			p.has |= 1u << i;
	char guid[64];
	SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof(guid));
	p.permanent_id = permanent_id(guid, slot);
	for (int a = 0; a < AXIS_COUNT; a++)
		p.axis[a] = SDL_GetGamepadAxis(gp, (SDL_GamepadAxis)a);
	p.buttons = 0;
	for (int b = 0; b < 32 && b < SDL_GAMEPAD_BUTTON_COUNT; b++)
		if (SDL_GetGamepadButton(gp, (SDL_GamepadButton)b))
			p.buttons |= 1u << b;
	p.serial = next_serial++;
	p.ident = me;
}

void pad_added(SDL_JoystickID id)
{
	const GamepadIdentity me = identify(id);
	if (is_twin_of_kept(id, me))
		return;
	SDL_Gamepad *gp = SDL_OpenGamepad(id);
	if (!gp) {
		glog("host: gamepad %u would not open: %s", (unsigned)id, SDL_GetError());
		return;
	}
	SlotView view[MAX_PADS];
	SDL_LockMutex(pad_lock);
	view_slots(view);
	const SlotPlan plan = plan_slot(view, id, me);
	if (plan.already_open) {
		SDL_UnlockMutex(pad_lock);
		SDL_CloseGamepad(gp);
		return;
	}
	SDL_Gamepad *twins[MAX_PADS];
	const int twin_count = drop_twins(plan, id, me, twins);
	if (plan.slot < 0) {
		SDL_UnlockMutex(pad_lock);
		SDL_CloseGamepad(gp);
		glog("host: gamepad %u ignored, %d already in use", (unsigned)id, MAX_PADS);
		return;
	}
	fill_slot(plan.slot, id, gp, me);
	const std::string name = pads[plan.slot].name, extras = extras_text(pads[plan.slot].has);
	SDL_UnlockMutex(pad_lock);
	glog("host: gamepad %u \"%s\" kept, in slot %d%s", (unsigned)id, name.c_str(), plan.slot, extras.c_str());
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

void axis_moved(SDL_JoystickID id, int axis, int16 value)
{
	SDL_LockMutex(pad_lock);
	HostPad *p = connected_pad(id);
	if (p && axis < AXIS_COUNT)
		p->axis[axis] = value;
	SDL_UnlockMutex(pad_lock);
}

void button_changed(SDL_JoystickID id, int button, bool down)
{
	SDL_LockMutex(pad_lock);
	HostPad *p = connected_pad(id);
	if (p && button < 32) {
		if (down)
			p->buttons |= 1u << button;
		else
			p->buttons &= ~(1u << button);
	}
	SDL_UnlockMutex(pad_lock);
}

// --- The test controller ---

SDL_JoystickID virtual_id = 0;
SDL_Joystick *virtual_joystick = NULL;

// South to the pad's right, then two of the buttons only some controllers
// have, and not the others between them: SDL's buttons for a controller
// like Nintendo's N64 one
const uint32 VIRTUAL_BUTTONS = ((1u << (BUTTON_DPAD_RIGHT + 1)) - 1) | (1u << BUTTON_MISC1) | (1u << BUTTON_MISC2);

}	// namespace

bool host_supported(void)
{
	return true;
}

bool host_enabled(void)
{
	return enabled;
}

PadState host_read_pad(int slot)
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

bool host_pad_info(int slot, PadInfo &out)
{
	SDL_LockMutex(pad_lock);
	const bool connected = pads[slot].connected;
	if (connected) {
		out.name = pads[slot].name;
		for (int i = 0; i < S_COUNT; i++)
			out.control_names[i] = pads[slot].control_names[i];
		out.has = pads[slot].has;
		out.permanent_id = pads[slot].permanent_id;
		out.serial = pads[slot].serial;
	}
	SDL_UnlockMutex(pad_lock);
	return connected;
}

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

// SDL numbers the joystick's own buttons in the mask's order, leaving out
// those it does not have
bool virtual_button(int button, bool down)
{
	if (!virtual_joystick || button < 0 || button >= 32 || !((VIRTUAL_BUTTONS >> button) & 1))
		return false;
	int index = 0;
	for (int b = 0; b < button; b++)
		index += (VIRTUAL_BUTTONS >> b) & 1;
	return SDL_SetJoystickVirtualButton(virtual_joystick, index, down);
}

bool virtual_seen(int &others)
{
	bool seen = false;
	others = 0;
	SDL_LockMutex(pad_lock);
	for (int k = 0; k < MAX_PADS; k++) {
		if (pads[k].connected && pads[k].id == virtual_id)
			seen = true;
		else if (pads[k].connected)
			others++;
	}
	SDL_UnlockMutex(pad_lock);
	return seen;
}

}	// namespace gamepad

using namespace gamepad;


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


/*
 *  An SDL event, from the thread that handles them
 */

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
		axis_moved(e->gaxis.which, e->gaxis.axis, e->gaxis.value);
		return true;
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
		button_changed(e->gbutton.which, e->gbutton.button, e->gbutton.down);
		return true;
	default:
		return false;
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

#endif	// GAMEPAD_HAVE_SDL3
