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
 *  entry comes here. Each host controller becomes one ISp device with six
 *  axes, a pad and eleven buttons, in SDL's standard layout, then any
 *  misc, paddle or touchpad buttons the controller has. When an
 *  application starts ISp with a list of needs, the device's Init routine
 *  picks a control for each need it can serve; from then on the values are
 *  pushed both to the device's own elements and to the application's
 *  virtual elements.
 *
 *  This file is the guest side: the calls into ISp and the driver's
 *  routines. The rules it follows are in gamepad_model.cpp. The host's
 *  controllers come through gamepad_host.h; the emulation thread, which
 *  runs everything here, is the only one to call guest code.
 *
 *  ISp's structures and constants are described where they are defined, in
 *  gamepad_model.h, in our own words. How they were found is in PLAN.md's
 *  gamepad section before it was shortened: git show d2c3d858:PLAN.md.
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

#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace gamepad {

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

// From the low-memory global CurApName, which the Process Manager switches
// with each program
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

}	// namespace gamepad

using namespace gamepad;

namespace {

// --- The driver, as each loaded copy of it sees the guest ---

struct Binding {
	uint32 element;			// The application's virtual element
	Choice choice;			// The control that serves it, and how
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
static_assert((int)SCR_END <= (int)GAMEPAD_SCRATCH_SIZE, "the driver's scratch room is too small");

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

// --- Making and disposing of devices ---

void release_device(uint32 toc, Device &d);

// Take the device out of the list before calling this: ISp may tickle the
// others meanwhile
void dispose_device(uint32 toc, Device &d)
{
	release_device(toc, d);
	GuestHeapCall("gamepad: ISpDevice_Dispose()", d.ref);
	for (size_t i = 0; i < d.elements.size(); i++)
		call_macos1(import(toc, ISP_ELEMENT_DISPOSE), d.elements[i].ref);
	const int16 err = (int16)call_macos1(import(toc, ISP_DEVICE_DISPOSE), d.ref);
	glog("guest %#x: device for slot %d disposed (%d)", toc, d.slot, err);
}

// Asks ISp for a device for the slot's controller, and reads its
// definition back, to check our idea of its layout
bool new_device(uint32 toc, int slot, const PadInfo &pad, Device &d)
{
	const uint32 def = scratch(toc, SCR_DEVICE_DEF);
	Mac_memset(def, 0, DEVICE_DEF_SIZE);
	write_pstring(def, pad.name, 63);
	WriteMacInt32(def + 64, CLASS_GAMEPAD);
	WriteMacInt32(def + 68, OUR_IDENTIFIER);
	WriteMacInt32(def + 72, pad.permanent_id);
	const uint32 out = scratch(toc, SCR_OUT);
	WriteMacInt32(out, 0);
	const uint32 meta = call_tvect(toc, GAMEPAD_METAHANDLER);
	GuestHeapCall("gamepad: ISpDevice_New()", slot);
	int16 err = (int16)call_macos4(import(toc, ISP_DEVICE_NEW), def, meta, slot, out);
	if (err) {
		glog("guest %#x: ISpDevice_New for slot %d failed (%d)", toc, slot, err);
		return false;
	}
	d.slot = slot;
	d.serial = pad.serial;
	d.ref = ReadMacInt32(out);
	d.active = true;
	d.released = false;
	d.last_tick_us = 0;
	glog("guest %#x: device %#x \"%s\" for slot %d", toc, d.ref, pad.name.c_str(), slot);

	const uint32 back = scratch(toc, SCR_READ_BACK);
	Mac_memset(back, 0, DEVICE_DEF_SIZE);
	err = (int16)call_macos3(import(toc, ISP_DEVICE_GET_DEFINITION), d.ref, DEVICE_DEF_SIZE, back);
	glog("guest %#x: read back (%d): \"%s\" class %s identifier %s id %#x", toc, err,
		pstring(back).c_str(), fourcc(ReadMacInt32(back + 64)).c_str(), fourcc(ReadMacInt32(back + 68)).c_str(),
		ReadMacInt32(back + 72));
	return true;
}

// Asks ISp for one of the device's elements. buttons: how many of the
// device's buttons came before, kept up to date here.
void new_element(uint32 toc, Device &d, Source source, const std::string &name, int &buttons)
{
	const Control &ctl = controls[source];
	const uint32 el = scratch(toc, SCR_ELEMENT_DEF);
	Mac_memset(el, 0, ELEMENT_DEF_SIZE);
	WriteMacInt32(el + 0, d.ref);
	WriteMacInt32(el + 4, ctl.group);
	write_pstring(el + 8, name, 63);
	WriteMacInt32(el + 72, ctl.kind);
	WriteMacInt32(el + 76, ctl.label);
	const uint32 config = scratch(toc, SCR_CONFIG);
	Mac_memset(config, 0, 8);
	const ElementConfig cfg = element_config(source, buttons);
	if (cfg.length == 1)
		WriteMacInt8(config, cfg.value);
	else if (cfg.length == 4)
		WriteMacInt32(config, cfg.value);
	WriteMacInt32(el + 80, config);
	WriteMacInt32(el + 84, cfg.length);
	WriteMacInt32(el + 88, 4);						// Data size
	const uint32 out = scratch(toc, SCR_OUT);
	WriteMacInt32(out, 0);
	GuestHeapCall("gamepad: ISpElement_New()", d.ref);
	int16 err = (int16)call_macos2(import(toc, ISP_ELEMENT_NEW), el, out);
	if (err) {
		glog("guest %#x: ISpElement_New for \"%s\" failed (%d)", toc, ctl.name, err);
		return;
	}
	Element e;
	e.source = source;
	e.ref = ReadMacInt32(out);
	e.last = 0;
	e.pushed = false;
	d.elements.push_back(e);
	if (element_read_back(source)) {
		const uint32 back = scratch(toc, SCR_READ_BACK);
		Mac_memset(back, 0, ELEMENT_INFO_SIZE);
		err = (int16)call_macos2(import(toc, ISP_ELEMENT_GET_INFO), e.ref, back);
		glog("guest %#x: element %#x read back (%d): label %s kind %s \"%s\"", toc, e.ref, err,
			fourcc(ReadMacInt32(back)).c_str(), fourcc(ReadMacInt32(back + 4)).c_str(), pstring(back + 8).c_str());
	}
}

bool create_device(uint32 toc, Copy &c, int slot)
{
	PadInfo pad;
	if (!host_pad_info(slot, pad))
		return false;
	Device d;
	if (!new_device(toc, slot, pad, d))
		return false;
	int buttons = 0;
	for (int i = 0; i < S_COUNT; i++)
		if ((pad.has >> i) & 1)
			new_element(toc, d, (Source)i, pad.control_names[i], buttons);
	c.devices.push_back(d);
	return true;
}

// Devices for controllers that came, none for those that went
void sync_devices(uint32 toc, Copy &c)
{
	for (size_t i = 0; i < c.devices.size(); ) {
		const PadState s = host_read_pad(c.devices[i].slot);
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
		if (host_read_pad(slot).connected)
			create_device(toc, c, slot);
	}
}

// --- Choosing controls for an application's needs ---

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
	std::vector<Choice> taken;
	for (uint32 i = 0; i < count && i < 256; i++) {
		const uint32 n = needs + NEED_SIZE * i;
		const uint32 kind = ReadMacInt32(n + 68), label = ReadMacInt32(n + 72), flags = ReadMacInt32(n + 76);
		const bool was_used = used && ReadMacInt8(used + i);
		Choice ch;
		const bool ok = need_wanted(flags, was_used) && choose(taken, kind, label, ch);
		glog("  need %u \"%s\" kind %s label %s player %u group %u flags %#x%s -> %s%s", i, pstring(n).c_str(),
			fourcc(kind).c_str(), fourcc(label).c_str(), ReadMacInt8(n + 66), ReadMacInt8(n + 67), flags,
			was_used ? " (used)" : "", ok ? controls[ch.source].name : "-", ok ? mode_name(ch.mode) : "");
		if (!ok)
			continue;
		Binding b;
		b.element = ReadMacInt32(virt + 4 * i);
		b.choice = ch;
		b.last = 0;
		b.pushed = false;
		d->bindings.push_back(b);
		taken.push_back(ch);
		if (used)
			WriteMacInt8(used + i, 1);
	}
	return OS_NO_ERR;
}

// --- Pushing values ---

// Hands values to ISp for one tick. Each carries the time, which is asked
// of ISp once, before the first.
struct Pusher {
	uint32 toc;
	bool have_time;

	explicit Pusher(uint32 toc_) : toc(toc_), have_time(false) {}

	// note: say in the log, the first time ever, what ISpUptime gave
	void stamp(bool note)
	{
		if (have_time)
			return;
		call_macos1(import(toc, ISP_UPTIME), scratch(toc, SCR_TIME));	// An 8-byte result, returned through r3
		have_time = true;
		static bool shown = false;
		if (note && !shown) {
			shown = true;
			glog("guest %#x: ISpUptime gave %08x %08x (zero: not returned through r3)", toc,
				ReadMacInt32(scratch(toc, SCR_TIME)), ReadMacInt32(scratch(toc, SCR_TIME) + 4));
		}
	}

	void simple(uint32 element, uint32 value, bool note = false)
	{
		stamp(note);
		call_macos3(import(toc, ISP_ELEMENT_PUSH_SIMPLE_DATA), element, value, scratch(toc, SCR_TIME));
	}

	void movement(uint32 element, const Movement &mv)
	{
		stamp(false);
		const uint32 m = scratch(toc, SCR_MOVEMENT);
		WriteMacInt32(m, mv.x);
		WriteMacInt32(m + 4, mv.y);
		WriteMacInt32(m + 8, mv.direction);
		call_macos4(import(toc, ISP_ELEMENT_PUSH_COMPLEX_DATA), element, 12, m, scratch(toc, SCR_TIME));
	}
};

// The device's own elements: those whose value changed
void push_elements(Pusher &p, Device &d, const PadState &s)
{
	for (size_t i = 0; i < d.elements.size(); i++) {
		Element &e = d.elements[i];
		const uint32 v = control_value(s, e.source);
		if (e.pushed && v == e.last)
			continue;
		p.simple(e.ref, v, true);
		e.last = v;
		e.pushed = true;
	}
}

// One of the application's needs, from the control chosen for it. dt: the
// seconds since the device's last tick.
void push_binding(Pusher &p, Binding &b, const PadState &s, double dt)
{
	uint32 v = control_value(s, b.choice.source);
	switch (b.choice.mode) {
	case M_SAME:
		break;
	case M_TRIGGER_AS_BUTTON:
		v = trigger_as_button(v);
		break;
	case M_PAD_AS_BUTTON:
		v = pad_as_button(s.buttons, b.choice.arg);
		break;
	case M_STICK_AS_DELTA:
		// How far the stick moved the view since the last tick: pushed each
		// tick it moves, whatever was pushed before
		if (stick_as_delta(v, dt, v))
			p.simple(b.element, v);
		return;
	case M_STICK_AS_MOVEMENT: {
		const Movement mv = stick_as_movement(s);
		if (b.pushed && mv.key == b.last)
			return;
		p.movement(b.element, mv);
		b.last = mv.key;
		b.pushed = true;
		return;
	}
	}
	if (b.pushed && v == b.last)
		return;
	p.simple(b.element, v);
	b.last = v;
	b.pushed = true;
}

void push_state(uint32 toc, Device &d, const PadState &s)
{
	const uint64 now = GetTicks_usec();
	const double dt = d.last_tick_us ? (now - d.last_tick_us) / 1e6 : 0;
	d.last_tick_us = now;
	Pusher p(toc);
	push_elements(p, d, s);
	if (!d.active)
		return;
	for (size_t i = 0; i < d.bindings.size(); i++)
		push_binding(p, d.bindings[i], s, dt);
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

void update_device(uint32 toc, Device &d)
{
	const PadState s = host_read_pad(d.slot);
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

// --- The device's routines, by selector ---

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

// --- The driver's routines ---

uint32 driver_call(uint32 call, uint32 toc, const uint32 *a)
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
		// (Boolean *valid): our devices are whatever the host has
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

// Whether a stub has this build's layout (gamepad_stub.h). A stub from
// another build has its imports and data elsewhere, so a refused one gets
// paramErr and nothing else: no call into the guest. Each refusal of a
// driver's initialisation or of the probe is logged, other calls once per
// data section, both to GAMEPAD_LOG and to standard error.
bool stub_matches(StubCall stub, uint32 toc)
{
	uint32 magic = 0, version = 0;
	if (stub.layout == GAMEPAD_STUB_LAYOUT) {
		const uint32 header = toc + stub_header_offset(stub.call);
		magic = ReadMacInt32(header);
		version = ReadMacInt32(header + 4);
		if (stub_header_matches(magic, version))
			return true;
	}
	static std::set<uint32> told;
	if (stub.call == GAMEPAD_INIT || stub.call == GAMEPAD_PROBE_MAIN || told.insert(toc).second) {
		const std::string line = stub_refusal(toc, stub, magic, version);
		glog("%s", line.c_str());
		fprintf(stderr, "gamepad: %s\n", line.c_str());
	}
	return false;
}

}	// namespace


/*
 *  The address the stubs jump to
 */

uint32 GamepadEntry(void)
{
	static uint32 entry_code = 0;
	if (!host_supported())
		return 0;
	if (!entry_code) {
		entry_code = SheepMem::ReserveProc(4);
		WriteMacInt32(entry_code, NativeOpcode(NATIVE_GAMEPAD));
	}
	return PrefsFindBool("gamepad") ? entry_code : 0;
}


/*
 *  A stub of the driver (or the probe) was called
 */

uint32 GamepadDispatch(uint32 r12, uint32 toc, const uint32 *a, uint32 sp)
{
	if (!host_supported())
		return (uint32)PARAM_ERR;
	const StubCall stub = split_r12(r12);
	if (!stub_matches(stub, toc))
		return (uint32)PARAM_ERR;
	if (stub.call == GAMEPAD_PROBE_MAIN)
		return probe_main(toc);
	if (stub.call >= GAMEPAD_CALL_COUNT)
		return (uint32)PARAM_ERR;

	// The guest code we call can be interrupted, and ISp tickles drivers
	// from interrupts: a tickle that finds us busy waits for the next
	static int depth = 0;
	if (is_tickle(stub.call) && depth > 0)
		return 0;
	depth++;
	const uint32 r = driver_call(stub.call, toc, a);
	depth--;
	return r;
}
