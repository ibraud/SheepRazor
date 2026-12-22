/*
 *  testctl_parse.h - Scripted test control channel: what needs no emulator
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  A command line taken apart, the command looked up, and the encodings
 *  the commands use. Functions of their arguments alone; tests/seamless
 *  includes this file by itself.
 */

#ifndef TESTCTL_PARSE_H
#define TESTCTL_PARSE_H

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <string>

namespace testctl {

// One command line
struct Line {
	char cmd[32];			// Its first word (31 characters of it at most)
	const char *args;		// What follows the command, leading spaces left out
	const char *whole;		// The line itself
};

// Take a line apart. False if it has no word in it. 'line' must outlive 'out'.
// (args starts strlen(cmd) characters into the line, as it always has: for
// a line that begins with white space, or a first word over 31 characters,
// that is inside the word.)
static inline bool Split(const std::string &line, Line &out)
{
	out.cmd[0] = 0;
	out.whole = line.c_str();
	out.args = out.whole;
	if (sscanf(line.c_str(), "%31s", out.cmd) != 1)
		return false;
	const char *args = line.c_str() + strlen(out.cmd);
	while (*args == ' ') args++;
	out.args = args;
	return true;
}

// A command: its name, what carries it out, and whether it is a pointer
// command, which takes priority over the host pointer for a while
struct Command {
	const char *name;
	std::string (*run)(const Line &line);
	bool pointer;
};

static inline const Command *Find(const Command *table, size_t count, const char *name)
{
	for (size_t i = 0; i < count; i++)
		if (!strcmp(table[i].name, name))
			return &table[i];
	return NULL;
}

// A name in a list of names that ends with NULL: its place, or -1
static inline int Index(const char *const *names, const char *name)
{
	for (int i = 0; names[i]; i++)
		if (!strcmp(names[i], name))
			return i;
	return -1;
}

// Bytes written as pairs of hex digits. False unless 'hex' holds exactly
// 'count' pairs of them.
static inline bool HexBytes(const char *hex, unsigned char *out, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		unsigned int b;
		if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) || sscanf(hex + 2 * i, "%2x", &b) != 1)
			return false;
		out[i] = (unsigned char)b;
	}
	return true;
}

// Pixel x of a frame buffer row at 'bits' bits, with colours 'pal' (red,
// green, blue members) at 1 to 8
template <class Colour>
static inline void FrameRGB(const unsigned char *src, int x, int bits, const Colour *pal, unsigned char &r, unsigned char &g, unsigned char &b)
{
	if (bits == 32) {				// xRGB, big endian
		r = src[x * 4 + 1]; g = src[x * 4 + 2]; b = src[x * 4 + 3];
	} else if (bits == 16) {		// xRRRRRGG GGGBBBBB, big endian; 5 bits widened as SDL does
		const unsigned short v = (unsigned short)((src[x * 2] << 8) | src[x * 2 + 1]);
		r = (v >> 10) & 0x1f; g = (v >> 5) & 0x1f; b = v & 0x1f;
		r = (unsigned char)((r << 3) | (r >> 2)); g = (unsigned char)((g << 3) | (g >> 2)); b = (unsigned char)((b << 3) | (b >> 2));
	} else {						// Indexed, most significant bits first
		const int per_byte = 8 / bits;
		const int shift = (per_byte - 1 - (x % per_byte)) * bits;
		const unsigned char idx = (src[x / per_byte] >> shift) & ((1 << bits) - 1);
		r = pal[idx].red; g = pal[idx].green; b = pal[idx].blue;
	}
}

// The 54-byte header of a 24-bit BMP file of w x h pixels whose rows take
// 'size' bytes in all, and the bytes one of its rows takes
static inline int BmpRowBytes(int w) { return (w * 3 + 3) & ~3; }

static inline void BmpHeader(unsigned char hdr[54], int w, int h, unsigned int size)
{
	struct Put { static void u32(unsigned char *p, unsigned int v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); } };
	memset(hdr, 0, 54);
	hdr[0] = 'B'; hdr[1] = 'M';
	Put::u32(hdr + 2, 54 + size);
	Put::u32(hdr + 10, 54);
	Put::u32(hdr + 14, 40);
	Put::u32(hdr + 18, (unsigned int)w);
	Put::u32(hdr + 22, (unsigned int)h);
	hdr[26] = 1;
	hdr[28] = 24;
	Put::u32(hdr + 34, size);
}

}

#endif
