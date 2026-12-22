/*
 *  test_formats.cpp - RAVE's pixel types (rave_formats.h)
 *
 *  Each type's row reader against pixels worked out by hand, the index
 *  rows of the colour-table types, and which types images and draw
 *  contexts may have.
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "rave_formats.h"

#include <stdio.h>
#include <initializer_list>
#include <vector>

using namespace rave;

static int failures = 0, checks = 0;

static void check(bool ok, const char *what, uint32_t got = 0)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL %s (%#x)\n", what, got);
	}
}

// A row of the given bytes reads as the given pixels
static void row(const char *what, uint32_t type, std::initializer_list<uint8_t> bytes, std::initializer_list<uint32_t> want)
{
	const PixelFormat *f = pixel_format(type);
	check(f && f->read_row, what);
	if (!f || !f->read_row)
		return;
	const std::vector<uint8_t> in(bytes);
	const std::vector<uint32_t> expect(want);
	std::vector<uint32_t> out(expect.size() + 1, 0xdeadbeef);
	const uint32_t all = f->read_row(&in[0], (int)expect.size(), &out[0]);
	uint32_t and_of_all = 0xffffffff;
	for (size_t i = 0; i < expect.size(); i++) {
		check(out[i] == expect[i], what, out[i]);
		and_of_all &= expect[i];
	}
	check(all == and_of_all, "the reader returns its pixels ANDed", all);
	check(out[expect.size()] == 0xdeadbeef, "nothing is written past the row");
}

int main()
{
	row("RGB16: white, black, the top bit means nothing, mid grey", Px_RGB16,
		{ 0x7f, 0xff, 0x00, 0x00, 0x80, 0x00, 0x42, 0x10 }, { 0xffffffff, 0xff000000, 0xff000000, 0xff848484 });
	row("RGB16: one channel each, widened by its top bits", Px_RGB16,
		{ 0x7c, 0x00, 0x03, 0xe0, 0x00, 0x1f, 0x04, 0x21 }, { 0xffff0000, 0xff00ff00, 0xff0000ff, 0xff080808 });
	row("ARGB16: the top bit is alpha", Px_ARGB16,
		{ 0x80, 0x00, 0x7f, 0xff, 0xfc, 0x00 }, { 0xff000000, 0x00ffffff, 0xffff0000 });
	row("RGB32: the first byte is not alpha", Px_RGB32,
		{ 0x12, 0x34, 0x56, 0x78, 0x00, 0xff, 0x00, 0xff }, { 0xff345678, 0xffff00ff });
	row("ARGB32", Px_ARGB32,
		{ 0x12, 0x34, 0x56, 0x78, 0xff, 0x00, 0x00, 0x01 }, { 0x12345678, 0xff000001 });
	row("ARGB 4444: each nibble times 17", Px_ARGB16_4444,
		{ 0xf0, 0x00, 0x12, 0x34, 0x0f, 0xff }, { 0xff000000, 0x11223344, 0x00ffffff });
	row("RGB 332", Px_RGB8_332,
		{ 0xff, 0xe0, 0x1c, 0x03, 0x92, 0x00 }, { 0xffffffff, 0xffff0000, 0xff00ff00, 0xff0000ff, 0xff9191aa, 0xff000000 });
	row("I8: grey", Px_I8, { 0x7b, 0x00, 0xff }, { 0xff7b7b7b, 0xff000000, 0xffffffff });
	row("AI 88: alpha, then grey", Px_AI16_88, { 0x40, 0x7b, 0xff, 0x00 }, { 0x407b7b7b, 0xff000000 });
	row("Alpha1: white where the bit is set, the high bit first, into a second byte", Px_Alpha1,
		{ 0xa1, 0x40 }, { 0xffffffff, 0x00ffffff, 0xffffffff, 0x00ffffff, 0x00ffffff, 0x00ffffff, 0x00ffffff, 0xffffffff, 0x00ffffff, 0xffffffff });

	const uint8_t bytes[3] = { 0xab, 0x01, 0xf0 };
	uint8_t index[6];
	read_index_row(bytes, 3, 8, index);
	check(index[0] == 0xab && index[1] == 0x01 && index[2] == 0xf0, "CL8: a byte an index");
	read_index_row(bytes, 5, 4, index);
	check(index[0] == 0xa && index[1] == 0xb && index[2] == 0 && index[3] == 1 && index[4] == 0xf, "CL4: the high half first");

	check(pixel_format(Px_CL8) && pixel_format(Px_CL8)->index_bits == 8 && !pixel_format(Px_CL8)->read_row, "CL8 is read as indexes");
	check(pixel_format(Px_CL4) && pixel_format(Px_CL4)->index_bits == 4 && !pixel_format(Px_CL4)->read_row, "CL4 is read as indexes");
	for (uint32_t type : { 7u, 8u, (uint32_t)Px_ACL16_88, 14u, 33u, 0xffffffffu })
		check(pixel_format(type) == NULL, "a type that images cannot have", type);
	check(pixel_type_mask(false) == 0x367f, "the types a texture or bitmap can have", pixel_type_mask(false));
	check(pixel_type_mask(true) == 0x1e, "the types a draw context's memory can have", pixel_type_mask(true));
	for (uint32_t type = 0; type < Px_COUNT; type++) {
		const PixelFormat *f = pixel_format(type);
		const int want = type == Px_RGB16 || type == Px_ARGB16 ? 2 : type == Px_RGB32 || type == Px_ARGB32 ? 4 : 0;
		check((f ? f->target_bytes : 0) == want, "bytes a pixel of a context's memory", type);
	}
	printf("pixel types: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
