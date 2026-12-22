/*
 *  test_gamma.cpp - Check the gamma ramp's table (gamma_ramp.h)
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Run by run.sh. Needs neither SDL nor an emulator.
 */

#include "gamma_ramp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace gamma_ramp;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const int FULL[3] = { 100, 100, 100 };

// A ramp like the one Mac OS sets when it starts (9.0.4: 0, 98, 158, 209, 255 at 0, 64, 128, 192, 255)
static void mac_ramp(Table t)
{
	for (int i = 0; i < 256; i++)
		t[0][i] = t[1][i] = t[2][i] = (uint8_t)(255.0 * pow(i / 255.0, 1.8 / 2.5) + 0.5);
}

static void identity(Table t)
{
	for (int i = 0; i < 256; i++)
		t[0][i] = t[1][i] = t[2][i] = i;
}

static void scaled(Table t, const Table from, int r, int g, int b)
{
	const int p[3] = { r, g, b };
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < 256; i++)
			t[c][i] = from[c][i] * p[c] / 100;
}

static bool is_identity(const Table t)
{
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < 256; i++)
			if (t[c][i] != i)
				return false;
	return true;
}

static void test_base_index(void)
{
	uint8_t id[256], flat[256], steep[256];
	for (int i = 0; i < 256; i++) {
		id[i] = i;
		flat[i] = i < 100 ? i : i < 150 ? 100 : i - 50;		// A flat run of 100 from 100 to 150
		steep[i] = i < 128 ? 0 : 255;
	}
	CHECK(base_index(id, 77, 3) == 77, "identity");
	CHECK(base_index(flat, 100, 120) == 120, "inside a flat run: the entry itself");
	CHECK(base_index(flat, 100, 20) == 100, "left of a flat run: its near end, got %d", base_index(flat, 100, 20));
	CHECK(base_index(flat, 100, 200) == 150, "right of a flat run: its near end, got %d", base_index(flat, 100, 200));
	CHECK(base_index(flat, 205, 0) == 255, "past the top: the last entry");
	CHECK(base_index(steep, 100, 0) == 127, "between two entries: the nearer, got %d", base_index(steep, 100, 0));
	CHECK(base_index(steep, 200, 0) == 128, "between two entries: the nearer, got %d", base_index(steep, 200, 0));
	uint8_t high[256];
	for (int i = 0; i < 256; i++)
		high[i] = 50 + i * 205 / 255;
	CHECK(base_index(high, 10, 5) == 0, "below the bottom: the first entry");
}

static void test_ramp(void)
{
	Table id, mac, t;
	identity(id);
	mac_ramp(mac);

	// The identity, then the Mac's own: neither changes a pixel, and the second is the base
	Ramp r;
	CHECK(!r.update(id, FULL) && !r.set && !r.base_taken, "the identity set something");
	CHECK(!r.update(mac, FULL) && !r.set && r.base_taken, "the Mac's own ramp set something, or is not the base");
	CHECK(memcmp(r.base, mac, sizeof(Table)) == 0, "the base is not the Mac's ramp");

	// Half a fade: each value is shown as the one the base gives half of
	scaled(t, mac, 50, 50, 50);
	CHECK(r.update(t, FULL) && r.set, "half a fade changed nothing");
	bool near = true;
	for (int i = 0; i < 256; i++) {
		const int want = mac[0][i] * 50 / 100, got = mac[0][r.lut[0][i]];
		const int next = r.lut[0][i] < 255 ? mac[0][r.lut[0][i] + 1] : 255, prev = r.lut[0][i] > 0 ? mac[0][r.lut[0][i] - 1] : 0;
		if (abs(got - want) > abs(next - want) || abs(got - want) > abs(prev - want))
			near = false;
	}
	CHECK(near, "half a fade: not the nearest entries of the base");
	CHECK(r.lut[0][255] == 97 && r.lut[1][255] == 97 && r.lut[2][255] == 97, "half a fade: white shown as %d", r.lut[0][255]);
	CHECK(r.apply(0x12ffffff) == 0xff616161, "apply: %08x", r.apply(0x12ffffff));
	CHECK(!r.update(t, FULL), "the same ramp again changed something");

	// The same through the test channel's percentages
	Ramp p;
	p.update(mac, FULL);
	const int half[3] = { 50, 50, 50 };
	CHECK(p.update(mac, half) && memcmp(p.lut, r.lut, sizeof(Table)) == 0, "percentages give another table than a scaled ramp");

	// A fade to black is black; one colour alone can fade
	scaled(t, mac, 0, 0, 0);
	CHECK(r.update(t, FULL) && r.set, "a fade to black changed nothing");
	bool black = true;
	for (int c = 0; c < 3; c++)
		for (int i = 0; i < 256; i++)
			black = black && r.lut[c][i] == 0;
	CHECK(black, "a fade to black is not black");
	scaled(t, mac, 100, 0, 100);
	r.update(t, FULL);
	CHECK(r.lut[0][200] == 200 && r.lut[1][200] == 0 && r.lut[2][200] == 200, "green alone faded: %d %d %d", r.lut[0][200], r.lut[1][200], r.lut[2][200]);

	// Back to the Mac's own: nothing is done again
	CHECK(r.update(mac, FULL) && !r.set, "back at the base, pixels still change");
	CHECK(is_identity(r.lut), "back at the base, the table is not the identity");

	// A first ramp that is not a full one (a fade already under way) is no base: the identity is
	Ramp f;
	scaled(t, mac, 50, 50, 50);
	CHECK(f.update(t, FULL) && f.set && !f.base_taken, "a faded ramp was taken as the base");
	CHECK(f.lut[0][255] == mac[0][255] * 50 / 100, "against the identity: white shown as %d", f.lut[0][255]);
	f.update(mac, FULL);
	CHECK(f.base_taken && !f.set, "the Mac's ramp after a fade was not taken as the base");

	// A ramp that falls is no base either
	Ramp g;
	for (int i = 0; i < 256; i++)
		t[0][i] = t[1][i] = t[2][i] = 255 - i;
	g.update(t, FULL);
	CHECK(!g.base_taken && g.set && g.lut[0][0] == 255 && g.lut[0][255] == 0, "an inverted ramp: base %d, black shown as %d", g.base_taken, g.lut[0][0]);
}

int main(void)
{
	test_base_index();
	test_ramp();
	if (failures) {
		printf("gamma_ramp: %d checks failed\n", failures);
		return 1;
	}
	printf("gamma_ramp: the base, fades, percentages and ramps that are no base match\n");
	return 0;
}
