/*
 *  gamma_ramp.cpp - The guest's gamma ramp, as a table for its pixels
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "gamma_ramp.h"

#include <string.h>
#include <algorithm>

namespace gamma_ramp {

int base_index(const uint8_t *base, int v, int i)
{
	if (base[i] == v)
		return i;
	int j = 0;
	while (j < 256 && base[j] < v)
		j++;
	if (j == 256)
		return 255;
	if (base[j] == v) {					// A flat run of v: the end nearer i
		int k = j;
		while (k < 255 && base[k + 1] == v)
			k++;
		return i < j ? j : k;
	}
	if (j == 0)
		return 0;
	return (int)(j - 1 + (double)(v - base[j - 1]) / (base[j] - base[j - 1]) + 0.5);
}

bool Ramp::update(const Table ramp, const int percent[3])
{
	Table now;
	bool now_set = false;
	bool identity = true, rising = true;
	for (int i = 0; i < 256; i++)
		for (int c = 0; c < 3; c++) {
			if (ramp[c][i] != i)
				identity = false;
			if (i > 0 && ramp[c][i] < ramp[c][i - 1])
				rising = false;
		}
	if (!base_taken) {
		bool full = rising && !identity;
		for (int c = 0; c < 3; c++)
			if (ramp[c][0] != 0 || ramp[c][255] != 255)
				full = false;
		if (full) {
			memcpy(base, ramp, sizeof(Table));
			base_taken = true;
		} else
			for (int i = 0; i < 256; i++)
				base[0][i] = base[1][i] = base[2][i] = i;
	}
	for (int c = 0; c < 3; c++) {
		const int scale = percent[c];
		for (int i = 0; i < 256; i++) {
			now[c][i] = base_index(base[c], std::min(255, ramp[c][i] * scale / 100), i);
			if (now[c][i] != i)
				now_set = true;
		}
	}
	if (now_set == set && (!now_set || memcmp(now, lut, sizeof(Table)) == 0))
		return false;
	memcpy(lut, now, sizeof(Table));
	set = now_set;
	return true;
}

}
