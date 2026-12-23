/*
 *  agl_font.cpp - The glyphs of a guest font, drawn by the guest's QuickDraw
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  aglUseFont wants each character of a font as a bitmap. The fonts are the
 *  guest's, so its QuickDraw draws them: into a black and white GrafPort of
 *  our own, whose bits are in the emulator's part of guest memory. The
 *  calls are InterfaceLib's, found by name and made as the application
 *  that called aglUseFont would make them; its own port is put back after.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "thunks.h"
#include "agl_font.h"

namespace agl_font {

namespace {

enum {
	Q_GETPORT, Q_SETPORT, Q_OPENPORT, Q_CLOSEPORT, Q_SETPORTBITS, Q_TEXTFONT, Q_TEXTFACE, Q_TEXTSIZE,
	Q_GETFONTINFO, Q_ERASERECT, Q_MOVETO, Q_DRAWCHAR, Q_CHARWIDTH, Q_COUNT
};

// Pascal strings: the length, then the name
const char *const names[Q_COUNT] = {
	"\007GetPort", "\007SetPort", "\010OpenPort", "\011ClosePort", "\013SetPortBits", "\010TextFont", "\010TextFace",
	"\010TextSize", "\013GetFontInfo", "\011EraseRect", "\006MoveTo", "\010DrawChar", "\011CharWidth"
};

// Our memory in the guest: the port that was current, the font's
// measures, a BitMap, and a GrafPort
enum { M_SAVED = 0, M_INFO = 4, M_BITMAP = 12, M_PORT = 28, M_SIZE = 28 + 108 };

}

bool Glyphs(int font, int face, int size, int first, int count, std::vector<Glyph> &out)
{
	out.clear();
	if (count <= 0 || count > 0x10000 || first < 0)
		return false;
	uint32 tv[Q_COUNT];
	for (int i = 0; i < Q_COUNT; i++) {
		tv[i] = FindLibSymbol("\014InterfaceLib", names[i]);
		if (tv[i] == 0)
			return false;
	}

	const uint32 mem = SheepMem::Reserve(M_SIZE);
	Mac_memset(mem, 0, M_SIZE);
	call_macos1(tv[Q_GETPORT], mem + M_SAVED);
	call_macos1(tv[Q_OPENPORT], mem + M_PORT);
	call_macos1(tv[Q_TEXTFONT], (uint32)(int16)font);
	call_macos1(tv[Q_TEXTFACE], (uint32)(face & 0xff));
	call_macos1(tv[Q_TEXTSIZE], (uint32)(int16)size);
	call_macos1(tv[Q_GETFONTINFO], mem + M_INFO);
	const int ascent = (int16)ReadMacInt16(mem + M_INFO), descent = (int16)ReadMacInt16(mem + M_INFO + 2);
	const int wid_max = (int16)ReadMacInt16(mem + M_INFO + 4);

	// Room for a character and for what a slanted or kerned one puts
	// outside its width, on either side and above and below
	const int margin = wid_max + 8, baseline = ascent + 4;
	const int w = (3 * wid_max + 16 + 15) & ~15, h = ascent + descent + 8;
	const int row_bytes = w / 8;
	bool ok = ascent >= 0 && descent >= 0 && wid_max >= 0 && w <= 2048 && h <= 2048 && (uint32)row_bytes * h <= 0x20000;
	if (ok) {
		const uint32 bits = SheepMem::Reserve(row_bytes * h);
		WriteMacInt32(mem + M_BITMAP, bits);
		WriteMacInt16(mem + M_BITMAP + 4, row_bytes);
		WriteMacInt16(mem + M_BITMAP + 6, 0);		// bounds: top, left, bottom, right
		WriteMacInt16(mem + M_BITMAP + 8, 0);
		WriteMacInt16(mem + M_BITMAP + 10, h);
		WriteMacInt16(mem + M_BITMAP + 12, w);
		call_macos1(tv[Q_SETPORTBITS], mem + M_BITMAP);
		out.resize(count);
		for (int i = 0; i < count; i++) {
			const int ch = first + i;
			if (ch > 255)				// One byte a character: there are no more
				continue;
			call_macos1(tv[Q_ERASERECT], mem + M_BITMAP + 6);
			call_macos2(tv[Q_MOVETO], margin, baseline);
			call_macos1(tv[Q_DRAWCHAR], ch);
			out[i].xmove = (int16)call_macos1(tv[Q_CHARWIDTH], ch);
			Crop(Mac2HostAddr(bits), row_bytes, w, h, margin, baseline, out[i]);
		}
		SheepMem::Release(row_bytes * h);
	}
	call_macos1(tv[Q_CLOSEPORT], mem + M_PORT);
	call_macos1(tv[Q_SETPORT], ReadMacInt32(mem + M_SAVED));
	SheepMem::Release(M_SIZE);
	return ok;
}

}
