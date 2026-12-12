// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// The rule that drops the MFi twin of a controller SDL lists twice
// (SheepRazor/src/include/gamepad_twin.h).

#include "gamepad_twin.h"
#include <stdio.h>

static int failures = 0;

static void check(const char *what, bool got, bool want)
{
	printf("%-58s %s\n", what, got == want ? "ok" : "FAIL");
	if (got != want)
		failures++;
}

static GamepadIdentity pad(char backend, uint16_t vendor, uint16_t product, const char *name)
{
	GamepadIdentity p;
	p.backend = backend;
	p.vendor = vendor;
	p.product = product;
	p.name = name;
	return p;
}

int main()
{
	// As a Switch Online N64 controller came up on a Mac with SDL 3.4.22
	const GamepadIdentity hid_n64 = pad('h', 0x057e, 0x2019, "Nintendo N64 Controller");
	const GamepadIdentity mfi_n64 = pad('m', GAMEPAD_VENDOR_APPLE, 0x0001, "N64 Controller");
	check("MFi \"N64 Controller\", HIDAPI \"Nintendo N64 Controller\"", gamepad_is_mfi_twin(mfi_n64, hid_n64), true);
	check("the same pair, the other way round", gamepad_is_mfi_twin(hid_n64, mfi_n64), false);

	// Two different controllers
	const GamepadIdentity hid_ps5 = pad('h', 0x054c, 0x0ce6, "PS5 Controller");
	const GamepadIdentity mfi_xbox = pad('m', GAMEPAD_VENDOR_APPLE, 0x0001, "Xbox Wireless Controller");
	check("MFi \"Xbox Wireless Controller\", HIDAPI \"PS5 Controller\"", gamepad_is_mfi_twin(mfi_xbox, hid_ps5), false);
	check("MFi \"N64 Controller\", HIDAPI \"PS5 Controller\"", gamepad_is_mfi_twin(mfi_n64, hid_ps5), false);

	// Only an MFi entry with Apple's vendor id, beside a HIDAPI entry
	const GamepadIdentity mfi_known = pad('m', 0x057e, 0x2019, "N64 Controller");
	check("MFi entry with a real vendor id", gamepad_is_mfi_twin(mfi_known, hid_n64), false);
	const GamepadIdentity iokit_n64 = pad(0, 0x057e, 0x2019, "Nintendo N64 Controller");
	check("beside an IOKit entry, not HIDAPI", gamepad_is_mfi_twin(mfi_n64, iokit_n64), false);
	const GamepadIdentity virt = pad('v', 0, 0, "SheepRazor Test Gamepad");
	check("the virtual controller", gamepad_is_mfi_twin(virt, hid_n64), false);
	const GamepadIdentity mfi_blank = pad('m', GAMEPAD_VENDOR_APPLE, 0x0001, "");
	check("MFi entry with no name", gamepad_is_mfi_twin(mfi_blank, hid_n64), false);

	printf("%s, %d failed\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
