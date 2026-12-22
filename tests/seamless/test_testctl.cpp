/*
 *  test_testctl.cpp - Tests of the test channel's command line handling
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  What testctl_parse.h has: a line taken apart, the command looked up,
 *  hex bytes, a frame buffer pixel at each depth and the BMP header. Run by
 *  tests/seamless/run.sh, which also checks that every command the comment
 *  at the top of testctl_commands.cpp lists is in its table, and the other
 *  way round.
 */

#include "../../SheepRazor/src/seamless/testctl_parse.h"

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAILED line %d: %s\n", __LINE__, #cond); } } while (0)

using namespace testctl;

static std::string last;
static std::string run_a(const Line &l) { last = std::string("a:") + l.args; return "ok a"; }
static std::string run_b(const Line &l) { last = std::string("b:") + l.whole; return "ok b"; }

struct Pal { unsigned char red, green, blue; };

static void test_split(void)
{
	Line l;
	std::string s = "mouse 10 20";
	CHECK(Split(s, l) && !strcmp(l.cmd, "mouse") && !strcmp(l.args, "10 20") && l.whole == s.c_str());
	s = "size";
	CHECK(Split(s, l) && !strcmp(l.cmd, "size") && !strcmp(l.args, ""));
	s = "shot    /tmp/a b.bmp";					// Spaces after the command go; those inside stay
	CHECK(Split(s, l) && !strcmp(l.args, "/tmp/a b.bmp"));
	s = "key\t5";									// A tab ends the command but is not skipped
	CHECK(Split(s, l) && !strcmp(l.cmd, "key") && !strcmp(l.args, "\t5"));
	s = "";
	CHECK(!Split(s, l));
	s = "   \t ";
	CHECK(!Split(s, l));
	// As it always was: the arguments start as many characters into the
	// line as the command is long, leading white space or not
	s = " up 1";
	CHECK(Split(s, l) && !strcmp(l.cmd, "up") && !strcmp(l.args, "p 1"));
	// A first word of over 31 characters is cut to 31, and the rest are its arguments
	s = "abcdefghijklmnopqrstuvwxyz0123456789 x";
	CHECK(Split(s, l) && strlen(l.cmd) == 31 && !strcmp(l.args, "56789 x"));
}

static void test_find(void)
{
	static const Command table[] = { { "alpha", run_a, false }, { "beta", run_b, true }, { "alphabet", run_b, false } };
	const size_t n = sizeof(table) / sizeof(table[0]);
	CHECK(Find(table, n, "alpha") == &table[0]);
	CHECK(Find(table, n, "beta") == &table[1] && table[1].pointer);
	CHECK(Find(table, n, "alphabet") == &table[2]);	// The whole name, not its start
	CHECK(Find(table, n, "alph") == NULL);
	CHECK(Find(table, n, "Alpha") == NULL);			// Case counts
	CHECK(Find(table, n, "") == NULL);
	CHECK(Find(table, 0, "alpha") == NULL);
	Line l;
	const std::string s = "alpha 1 2";
	Split(s, l);
	CHECK(Find(table, n, l.cmd)->run(l) == "ok a" && last == "a:1 2");
	const std::string t = "beta  x";
	Split(t, l);
	CHECK(Find(table, n, l.cmd)->run(l) == "ok b" && last == "b:beta  x");

	static const char *const names[] = { "move", "disable", "enable", NULL };
	CHECK(Index(names, "move") == 0 && Index(names, "enable") == 2);
	CHECK(Index(names, "mov") == -1 && Index(names, "") == -1 && Index(names, "enabled") == -1);
}

static void test_hex(void)
{
	unsigned char b[16];
	memset(b, 0xee, sizeof(b));
	CHECK(HexBytes("00ff7F", b, 3) && b[0] == 0 && b[1] == 0xff && b[2] == 0x7f && b[3] == 0xee);
	CHECK(HexBytes("", b, 0));
	CHECK(!HexBytes("0g", b, 1));
	CHECK(!HexBytes("g0", b, 1));
	CHECK(!HexBytes("0x12", b, 2));
	CHECK(!HexBytes("12 4", b, 2));
	CHECK(!HexBytes("-1", b, 1));
	CHECK(HexBytes("0123456789abcdefABCDEF0011223344", b, 16) && b[7] == 0xef && b[10] == 0xef && b[15] == 0x44);
	// Bytes before a bad pair are already written to 'out', which the caller does not use
	memset(b, 0xee, sizeof(b));
	CHECK(!HexBytes("12zz", b, 2) && b[0] == 0x12 && b[1] == 0xee);
}

static void test_frame_rgb(void)
{
	Pal pal[256];
	for (int i = 0; i < 256; i++) {
		pal[i].red = (unsigned char)i; pal[i].green = (unsigned char)(255 - i); pal[i].blue = (unsigned char)(i ^ 0x55);
	}
	unsigned char r, g, b;
	// 32 bits: x R G B
	const unsigned char p32[8] = { 0xaa, 1, 2, 3, 0xbb, 4, 5, 6 };
	FrameRGB(p32, 0, 32, pal, r, g, b); CHECK(r == 1 && g == 2 && b == 3);
	FrameRGB(p32, 1, 32, pal, r, g, b); CHECK(r == 4 && g == 5 && b == 6);
	// 16 bits: x RRRRR GGGGG BBBBB, 5 bits widened to 8 by repeating the top 3
	const unsigned char p16[6] = { 0x7c, 0x00, 0x03, 0xe0, 0x84, 0x21 };
	FrameRGB(p16, 0, 16, pal, r, g, b); CHECK(r == 255 && g == 0 && b == 0);
	FrameRGB(p16, 1, 16, pal, r, g, b); CHECK(r == 0 && g == 255 && b == 0);
	FrameRGB(p16, 2, 16, pal, r, g, b); CHECK(r == 8 && g == 8 && b == 8);		// The top bit is not colour
	// Indexed: most significant bits first
	const unsigned char p8[2] = { 0x12, 0xfe };
	FrameRGB(p8, 1, 8, pal, r, g, b); CHECK(r == 0xfe && g == 1 && b == (0xfe ^ 0x55));
	const unsigned char p4[1] = { 0xa3 };
	FrameRGB(p4, 0, 4, pal, r, g, b); CHECK(r == 0xa);
	FrameRGB(p4, 1, 4, pal, r, g, b); CHECK(r == 3);
	const unsigned char p2[1] = { 0x1b };					// 00 01 10 11
	for (int x = 0; x < 4; x++) {
		FrameRGB(p2, x, 2, pal, r, g, b); CHECK(r == x);
	}
	const unsigned char p1[2] = { 0x80, 0x01 };
	FrameRGB(p1, 0, 1, pal, r, g, b); CHECK(r == 1 && g == 254);
	FrameRGB(p1, 1, 1, pal, r, g, b); CHECK(r == 0 && g == 255);
	FrameRGB(p1, 15, 1, pal, r, g, b); CHECK(r == 1);
	FrameRGB(p1, 14, 1, pal, r, g, b); CHECK(r == 0);
}

static void test_bmp(void)
{
	CHECK(BmpRowBytes(1) == 4 && BmpRowBytes(2) == 8 && BmpRowBytes(4) == 12 && BmpRowBytes(1024) == 3072 && BmpRowBytes(5) == 16);
	unsigned char h[54];
	memset(h, 0xee, sizeof(h));
	BmpHeader(h, 640, 480, 921600);
	static const unsigned char want[54] = {
		'B', 'M', 0x36, 0x10, 0x0e, 0x00, 0, 0, 0, 0, 54, 0, 0, 0,		// File: size 921654, pixels at 54
		40, 0, 0, 0, 0x80, 0x02, 0, 0, 0xe0, 0x01, 0, 0, 1, 0, 24, 0,	// Info: 640 x 480, 1 plane, 24 bits
		0, 0, 0, 0, 0x00, 0x10, 0x0e, 0x00,								// No compression, 921600 bytes
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	CHECK(memcmp(h, want, 54) == 0);
}

int main(void)
{
	test_split();
	test_find();
	test_hex();
	test_frame_rgb();
	test_bmp();
	printf("%d checks, %d failed\n", checks, failures);
	return failures != 0;
}
