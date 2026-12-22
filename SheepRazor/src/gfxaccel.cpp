/*
 *  gfxaccel.cpp - Generic Native QuickDraw acceleration
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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
 */

#include "sysdeps.h"

#include "prefs.h"
#include "video.h"
#include "video_defs.h"

#define DEBUG 0
#include "debug.h"

#include <chrono>
#include <map>

/*
 *  SS_NQD_STATS=1: every 5 seconds, on standard error, what QuickDraw asked
 *  of the hooks: for each operation, transfer mode and depth, the calls and
 *  the pixels of their destination rectangles, drawn here ("native") or left
 *  to QuickDraw ("guest"), and the time spent drawing here.
 *
 *  Operations, as the hooks' codes: 0 a copy between pixel maps of one
 *  depth, 1 the same through a mask (a clip that is not a rectangle),
 *  2 a rectangle fill, 3 a fill through a mask, 4 a copy that changes depth
 *  or size, 5 lines and other small pieces, 6 other fills (ovals), 7 unseen.
 *  "why" gives the tests of the hook that failed: for a copy 1 colourizing
 *  (fields 0x18, 0x128), 2 field 0x130, 4 right to left (field 0x15c),
 *  8 row bytes of different signs, 16 a depth below 8 or two depths,
 *  32 a transfer mode not drawn here; for a fill 1 field 0x284.
 */

static int nqd_stats_on = -1;
struct nqd_stat { uint64 calls, pixels; };
static std::map<uint64, nqd_stat> nqd_stats;
static std::chrono::steady_clock::duration nqd_native_time;
static std::chrono::steady_clock::time_point nqd_last_report;

static void nqd_stat_note(uint32 p, int op, bool native, int why)
{
	if (nqd_stats_on < 0) {
		nqd_stats_on = getenv("SS_NQD_STATS") != NULL;
		nqd_last_report = std::chrono::steady_clock::now();
	}
	if (!nqd_stats_on)
		return;
	const int w = (int16)ReadMacInt16(p + acclDestRect + 6) - (int16)ReadMacInt16(p + acclDestRect + 2);
	const int h = (int16)ReadMacInt16(p + acclDestRect + 4) - (int16)ReadMacInt16(p + acclDestRect + 0);
	const bool to_screen = ReadMacInt32(p + acclDestBaseAddr) == screen_base;
	const bool copy = op == ACCL_BITBLT || op == ACCL_BLTMASK || op == 4;	// the source fields mean something
	const bool from_screen = copy && ReadMacInt32(p + acclSrcBaseAddr) == screen_base;
	const uint64 key = ((uint64)op << 56) | ((uint64)native << 55) | ((uint64)to_screen << 54) | ((uint64)from_screen << 53)
		| ((uint64)(why & 0xff) << 40) | ((uint64)(ReadMacInt32(p + acclTransferMode) & 0xff) << 32)
		| ((uint64)(copy ? ReadMacInt32(p + acclSrcPixelSize) & 0xff : 0) << 8) | (ReadMacInt32(p + acclDestPixelSize) & 0xff);
	nqd_stat &st = nqd_stats[key];
	st.calls++;
	st.pixels += (w > 0 && h > 0) ? (uint64)w * h : 0;
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (now - nqd_last_report < std::chrono::seconds(5))
		return;
	fprintf(stderr, "nqd-stats: %.1f ms drawing here\n", std::chrono::duration<double, std::milli>(nqd_native_time).count());
	for (std::map<uint64, nqd_stat>::iterator i = nqd_stats.begin(); i != nqd_stats.end(); ++i) {
		const uint64 k = i->first;
		fprintf(stderr, "nqd-stats: op %d %s to %s from %s why %x mode %d depth %d>%d calls %llu pixels %llu\n",
			(int)(k >> 56), (k >> 55) & 1 ? "native" : "guest", (k >> 54) & 1 ? "screen" : "memory",
			(k >> 53) & 1 ? "screen" : "memory", (int)((k >> 40) & 0xff), (int)((k >> 32) & 0xff),
			(int)((k >> 8) & 0xff), (int)(k & 0xff), (unsigned long long)i->second.calls, (unsigned long long)i->second.pixels);
	}
	nqd_stats.clear();
	nqd_native_time = std::chrono::steady_clock::duration::zero();
	nqd_last_report = now;
}

struct nqd_timer {
	std::chrono::steady_clock::time_point t0;
	nqd_timer() { if (nqd_stats_on > 0) t0 = std::chrono::steady_clock::now(); }
	~nqd_timer() { if (nqd_stats_on > 0) nqd_native_time += std::chrono::steady_clock::now() - t0; }
};


/*
 *	Utility functions
 */

// Return bytes per pixel for requested depth
static inline int bytes_per_pixel(int depth)
{
	int bpp;
	switch (depth) {
	case 8:
		bpp = 1;
		break;
	case 15: case 16:
		bpp = 2;
		break;
	case 24: case 32:
		bpp = 4;
		break;
	default:
		abort();
	}
	return bpp;
}

// Pass-through dirty areas to redraw functions
static inline void NQD_set_dirty_area(uint32 p)
{
	if (ReadMacInt32(p + acclDestBaseAddr) == screen_base) {
		int16 x = (int16)ReadMacInt16(p + acclDestRect + 2) - (int16)ReadMacInt16(p + acclDestBoundsRect + 2);
		int16 y = (int16)ReadMacInt16(p + acclDestRect + 0) - (int16)ReadMacInt16(p + acclDestBoundsRect + 0);
		int16 w  = (int16)ReadMacInt16(p + acclDestRect + 6) - (int16)ReadMacInt16(p + acclDestRect + 2);
		int16 h = (int16)ReadMacInt16(p + acclDestRect + 4) - (int16)ReadMacInt16(p + acclDestRect + 0);
		video_set_dirty_area(x, y, w, h);
	}
}


/*
 *	Rectangle filling
 */

template< int bpp >
static inline void do_fillrect(uint8 *dest, uint32 color, uint32 length)
{
#define FILL_1(PTR, OFS, VAL) ((uint8  *)(PTR))[OFS] = (VAL)
#define FILL_2(PTR, OFS, VAL) ((uint16 *)(PTR))[OFS] = (VAL)
#define FILL_4(PTR, OFS, VAL) ((uint32 *)(PTR))[OFS] = (VAL)
#define FILL_8(PTR, OFS, VAL) ((uint64 *)(PTR))[OFS] = (VAL)

#ifndef UNALIGNED_PROFITABLE
	// Align on 16-bit boundaries
	if (bpp < 16 && (((uintptr)dest) & 1)) {
		FILL_1(dest, 0, color);
		dest += 1; length -= 1;
	}

	// Align on 32-bit boundaries
	if (bpp < 32 && (((uintptr)dest) & 2) && length >= 2) {
		FILL_2(dest, 0, color);
		dest += 2; length -= 2;
	}
#endif

	// Fill 8-byte words
	if (length >= 8) {
		const uint64 c = (((uint64)color) << 32) | color;
		const int r = (length / 8) % 8;
		dest += r * 8;

		int n = ((length / 8) + 7) / 8;
		switch (r) {
		case 0: do {
				dest += 64;
				FILL_8(dest, -8, c);
		case 7: FILL_8(dest, -7, c);
		case 6: FILL_8(dest, -6, c);
		case 5: FILL_8(dest, -5, c);
		case 4: FILL_8(dest, -4, c);
		case 3: FILL_8(dest, -3, c);
		case 2: FILL_8(dest, -2, c);
		case 1: FILL_8(dest, -1, c);
				} while (--n > 0);
		}
	}

	// 32-bit cell to fill?
	if (length & 4) {
		FILL_4(dest, 0, color);
		if (bpp <= 16)
			dest += 4;
	}

	// 16-bit cell to fill?
	if (bpp <= 16 && (length & 2)) {
		FILL_2(dest, 0, color);
		if (bpp <= 8)
			dest += 2;
	}

	// 8-bit cell to fill?
	if (bpp <= 8 && (length & 1))
		FILL_1(dest, 0, color);

#undef FILL_1
#undef FILL_2
#undef FILL_4
#undef FILL_8
}

void NQD_fillrect(uint32 p)
{
	D(bug("accl_fillrect %08x\n", p));
	nqd_timer tm;

	// Get filling parameters
	int16 dest_X = (int16)ReadMacInt16(p + acclDestRect + 2) - (int16)ReadMacInt16(p + acclDestBoundsRect + 2);
	int16 dest_Y = (int16)ReadMacInt16(p + acclDestRect + 0) - (int16)ReadMacInt16(p + acclDestBoundsRect + 0);
	int16 width  = (int16)ReadMacInt16(p + acclDestRect + 6) - (int16)ReadMacInt16(p + acclDestRect + 2);
	int16 height = (int16)ReadMacInt16(p + acclDestRect + 4) - (int16)ReadMacInt16(p + acclDestRect + 0);
	uint32 color = htonl(ReadMacInt32(p + acclPenMode) == 8 ? ReadMacInt32(p + acclForePen) : ReadMacInt32(p + acclBackPen));
	D(bug(" dest X %d, dest Y %d\n", dest_X, dest_Y));
	D(bug(" width %d, height %d\n", width, height));
	D(bug(" bytes_per_row %d color %08x\n", (int32)ReadMacInt32(p + acclDestRowBytes), color));

	// And perform the fill
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclDestPixelSize));
	const int dest_row_bytes = (int32)ReadMacInt32(p + acclDestRowBytes);
	uint8 *dest = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (dest_Y * dest_row_bytes) + (dest_X * bpp));
	width *= bpp;
	switch (bpp) {
	case 1:
		for (int i = 0; i < height; i++) {
			memset(dest, color, width);
			dest += dest_row_bytes;
		}
		break;
	case 2:
		for (int i = 0; i < height; i++) {
			do_fillrect<16>(dest, color, width);
			dest += dest_row_bytes;
		}
		break;
	case 4:
		for (int i = 0; i < height; i++) {
			do_fillrect<32>(dest, color, width);
			dest += dest_row_bytes;
		}
		break;
	}
}

bool NQD_fillrect_hook(uint32 p)
{
	D(bug("accl_fillrect_hook %08x\n", p));
	NQD_set_dirty_area(p);

	// Check if we can accelerate this fillrect
	if (ReadMacInt32(p + 0x284) != 0 && ReadMacInt32(p + acclDestPixelSize) >= 8) {
		const int transfer_mode = ReadMacInt32(p + acclTransferMode);
		if (transfer_mode == 8) {
			// Fill
			WriteMacInt32(p + acclDrawProc, NativeTVECT(NATIVE_NQD_FILLRECT));
			nqd_stat_note(p, ACCL_FILLRECT, true, 0);
			return true;
		}
		else if (transfer_mode == 10) {
			// Invert
			WriteMacInt32(p + acclDrawProc, NativeTVECT(NATIVE_NQD_INVRECT));
			nqd_stat_note(p, ACCL_FILLRECT, true, 0);
			return true;
		}
	}
	nqd_stat_note(p, ACCL_FILLRECT, false, (ReadMacInt32(p + 0x284) == 0 ? 1 : 0));
	return false;
}


/*
 *  The transfer modes drawn here besides srcCopy, for a source and a
 *  destination of one depth: the Boolean modes and transparent. Native
 *  QuickDraw calls a routine for every pixel of these.
 *
 *  What each gives was read from QuickDraw's own results on random pixels
 *  (Mac OS 9.0.4). With direct pixels (16 and 32 bits) the modes work on the
 *  colour bits as if black were 1, and the bits above the colour (the top
 *  bit of 16, the top byte of 32) are not inverted: with M the colour bits,
 *    srcOr S & D, srcXor S ^ D ^ M, srcBic (S ^ M) | D, notSrcCopy S ^ M,
 *    notSrcOr (S ^ M) & D, notSrcXor S ^ D, notSrcBic S | D.
 *  With 8-bit pixels they work on the pixel values:
 *    srcOr S | D, srcXor S ^ D, srcBic ~S & D, notSrcOr ~S | D,
 *    notSrcXor ~(S ^ D), notSrcBic S & D;
 *  notSrcCopy is left to QuickDraw, which does not simply invert the value.
 *  Transparent copies the source pixels that differ from the background
 *  pixel, compared whole.
 *
 *  Pixels are loaded and stored as they lie in guest memory: the operations
 *  are bitwise, or compare whole pixels, so the byte order does not matter,
 *  and K is given in guest order.
 */

template< class T > static inline T nqd_get(const uint8 *p) { T v; memcpy(&v, p, sizeof(T)); return v; }
template< class T > static inline void nqd_put(uint8 *p, T v) { memcpy(p, &v, sizeof(T)); }

// One row, from the left, a pixel at a time: where the source and the
// destination share a row the hook has checked that this order is right
#define NQD_ROW(NAME, EXPR) \
template< class T > static void NAME(uint8 *dst, const uint8 *src, int n, T k) \
{ \
	for (int i = 0; i < n; i++, src += sizeof(T), dst += sizeof(T)) { \
		const T s = nqd_get<T>(src), d = nqd_get<T>(dst); \
		(void)d; (void)k; \
		nqd_put<T>(dst, (T)(EXPR)); \
	} \
}
NQD_ROW(nqd_row_and, s & d)
NQD_ROW(nqd_row_or, s | d)
NQD_ROW(nqd_row_xor, s ^ d)
NQD_ROW(nqd_row_xor_k, s ^ d ^ k)
NQD_ROW(nqd_row_not, s ^ k)
NQD_ROW(nqd_row_not_or, (s ^ k) | d)
NQD_ROW(nqd_row_not_and, (s ^ k) & d)
NQD_ROW(nqd_row_transparent, s == k ? d : s)
#undef NQD_ROW

enum {
	NQD_MODE_TRANSPARENT = 36
};

// The row routine for a mode, or NULL when the mode is left to QuickDraw
template< class T > static void (*nqd_row_proc(int mode, bool indexed))(uint8 *, const uint8 *, int, T)
{
	if (mode == NQD_MODE_TRANSPARENT)
		return nqd_row_transparent<T>;
	if (indexed) {
		switch (mode) {
		case 1: return nqd_row_or<T>;
		case 2: return nqd_row_xor<T>;
		case 3: return nqd_row_not_and<T>;
		case 5: return nqd_row_not_or<T>;
		case 6: return nqd_row_xor_k<T>;
		case 7: return nqd_row_and<T>;
		}
		return NULL;
	}
	switch (mode) {
	case 1: return nqd_row_and<T>;
	case 2: return nqd_row_xor_k<T>;
	case 3: return nqd_row_not_or<T>;
	case 4: return nqd_row_not<T>;
	case 5: return nqd_row_not_and<T>;
	case 6: return nqd_row_xor<T>;
	case 7: return nqd_row_or<T>;
	}
	return NULL;
}

// The constant a mode's row routine takes: the background pixel for
// transparent, else the bits to invert, both as they lie in guest memory
template< class T > static T nqd_row_const(uint32 p, int mode)
{
	if (mode == NQD_MODE_TRANSPARENT)
		return nqd_get<T>(Mac2HostAddr(p + acclBackPen));	// the pen holds the pixel, repeated to 32 bits
	static const uint8 colour_bits[4][4] = { { 0xff }, { 0x7f, 0xff }, { 0 }, { 0x00, 0xff, 0xff, 0xff } };
	return nqd_get<T>(colour_bits[sizeof(T) - 1]);
}

template< class T > static void nqd_blit_rows(uint32 p, int mode, uint8 *src, uint8 *dst, int src_step, int dst_step, int width, int height)
{
	void (*row)(uint8 *, const uint8 *, int, T) = nqd_row_proc<T>(mode, sizeof(T) == 1);
	const T k = nqd_row_const<T>(p, mode);
	for (int i = 0; i < height; i++) {
		row(dst, src, width, k);
		src += src_step;
		dst += dst_step;
	}
}

// Can NQD_bitblt draw this mode at this depth? (Not srcCopy, which the hook takes first)
static bool nqd_blit_mode_ok(uint32 p, int mode, int depth)
{
	switch (depth) {
	case 8: {
		if (nqd_row_proc<uint8>(mode, true) == NULL)
			return false;
		// Pixel values mean the same in both pixel maps only with one colour table
		const uint32 src_table = ReadMacInt32(p + acclSrcPMTable), dest_table = ReadMacInt32(p + acclDestPMTable);
		if (src_table == dest_table)
			return true;
		if (src_table == 0 || dest_table == 0)
			return false;
		const uint32 src_ctab = ReadMacInt32(src_table), dest_ctab = ReadMacInt32(dest_table);
		return src_ctab != 0 && dest_ctab != 0 && ReadMacInt32(src_ctab) == ReadMacInt32(dest_ctab);	// ctSeed
	}
	case 16:
		return nqd_row_proc<uint16>(mode, false) != NULL;
	case 32:
		return nqd_row_proc<uint32>(mode, false) != NULL;
	}
	return false;
}

/*
 *  Rectangle inversion: of the colour bits only, as QuickDraw does it. (The
 *  bits above the colour used to be inverted as well.)
 */

void NQD_invrect(uint32 p)
{
	D(bug("accl_invrect %08x\n", p));
	nqd_timer tm;

	// Get inversion parameters
	int16 dest_X = (int16)ReadMacInt16(p + acclDestRect + 2) - (int16)ReadMacInt16(p + acclDestBoundsRect + 2);
	int16 dest_Y = (int16)ReadMacInt16(p + acclDestRect + 0) - (int16)ReadMacInt16(p + acclDestBoundsRect + 0);
	int16 width  = (int16)ReadMacInt16(p + acclDestRect + 6) - (int16)ReadMacInt16(p + acclDestRect + 2);
	int16 height = (int16)ReadMacInt16(p + acclDestRect + 4) - (int16)ReadMacInt16(p + acclDestRect + 0);
	D(bug(" dest X %d, dest Y %d\n", dest_X, dest_Y));
	D(bug(" width %d, height %d, bytes_per_row %d\n", width, height, (int32)ReadMacInt32(p + acclDestRowBytes)));

	//!!?? pen_mode == 14

	// And perform the inversion
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclDestPixelSize));
	const int dest_row_bytes = (int32)ReadMacInt32(p + acclDestRowBytes);
	uint8 *dest = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (dest_Y * dest_row_bytes) + (dest_X * bpp));
	for (int i = 0; i < height; i++) {
		switch (bpp) {
		case 1: nqd_row_not<uint8>(dest, dest, width, nqd_row_const<uint8>(p, 4)); break;
		case 2: nqd_row_not<uint16>(dest, dest, width, nqd_row_const<uint16>(p, 4)); break;
		case 4: nqd_row_not<uint32>(dest, dest, width, nqd_row_const<uint32>(p, 4)); break;
		}
		dest += dest_row_bytes;
	}
}


/*
 *	Isomorphic rectangle blitting
 */

void NQD_bitblt(uint32 p)
{
	D(bug("accl_bitblt %08x\n", p));
	nqd_timer tm;

	// Get blitting parameters
	int16 src_X  = (int16)ReadMacInt16(p + acclSrcRect + 2) - (int16)ReadMacInt16(p + acclSrcBoundsRect + 2);
	int16 src_Y  = (int16)ReadMacInt16(p + acclSrcRect + 0) - (int16)ReadMacInt16(p + acclSrcBoundsRect + 0);
	int16 dest_X = (int16)ReadMacInt16(p + acclDestRect + 2) - (int16)ReadMacInt16(p + acclDestBoundsRect + 2);
	int16 dest_Y = (int16)ReadMacInt16(p + acclDestRect + 0) - (int16)ReadMacInt16(p + acclDestBoundsRect + 0);
	int16 width  = (int16)ReadMacInt16(p + acclDestRect + 6) - (int16)ReadMacInt16(p + acclDestRect + 2);
	int16 height = (int16)ReadMacInt16(p + acclDestRect + 4) - (int16)ReadMacInt16(p + acclDestRect + 0);
	D(bug(" src addr %08x, dest addr %08x\n", ReadMacInt32(p + acclSrcBaseAddr), ReadMacInt32(p + acclDestBaseAddr)));
	D(bug(" src X %d, src Y %d, dest X %d, dest Y %d\n", src_X, src_Y, dest_X, dest_Y));
	D(bug(" width %d, height %d\n", width, height));

	// And perform the blit: from the top with positive row bytes, else from the bottom
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclSrcPixelSize));
	const int mode = ReadMacInt32(p + acclTransferMode);
	const bool down = (int32)ReadMacInt32(p + acclSrcRowBytes) > 0;
	const int src_row_bytes = down ? (int32)ReadMacInt32(p + acclSrcRowBytes) : -(int32)ReadMacInt32(p + acclSrcRowBytes);
	const int dst_row_bytes = down ? (int32)ReadMacInt32(p + acclDestRowBytes) : -(int32)ReadMacInt32(p + acclDestRowBytes);
	const int first_src_Y = down ? src_Y : src_Y + height - 1, first_dest_Y = down ? dest_Y : dest_Y + height - 1;
	uint8 *src = Mac2HostAddr(ReadMacInt32(p + acclSrcBaseAddr) + (first_src_Y * src_row_bytes) + (src_X * bpp));
	uint8 *dst = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (first_dest_Y * dst_row_bytes) + (dest_X * bpp));
	const int src_step = down ? src_row_bytes : -src_row_bytes, dst_step = down ? dst_row_bytes : -dst_row_bytes;
	if (mode != 0) {
		switch (bpp) {
		case 1: nqd_blit_rows<uint8>(p, mode, src, dst, src_step, dst_step, width, height); break;
		case 2: nqd_blit_rows<uint16>(p, mode, src, dst, src_step, dst_step, width, height); break;
		case 4: nqd_blit_rows<uint32>(p, mode, src, dst, src_step, dst_step, width, height); break;
		}
		return;
	}
	width *= bpp;
	for (int i = 0; i < height; i++) {
		memmove(dst, src, width);
		src += src_step;
		dst += dst_step;
	}
}

/*
  BitBlt transfer modes:
  0 : srcCopy
  1 : srcOr
  2 : srcXor
  3 : srcBic
  4 : notSrcCopy
  5 : notSrcOr
  6 : notSrcXor
  7 : notSrcBic
  32 : blend
  33 : addPin
  34 : addOver
  35 : subPin
  36 : transparent
  37 : adMax
  38 : subOver
  39 : adMin
  50 : hilite
*/

bool NQD_bitblt_hook(uint32 p)
{
	D(bug("accl_draw_hook %08x\n", p));
	NQD_set_dirty_area(p);

	// Check if we can accelerate this bitblt
	if (ReadMacInt32(p + 0x018) + ReadMacInt32(p + 0x128) == 0 &&
		ReadMacInt32(p + 0x130) == 0 &&
		ReadMacInt32(p + acclSrcPixelSize) >= 8 &&
		ReadMacInt32(p + acclSrcPixelSize) == ReadMacInt32(p + acclDestPixelSize) &&
		(int32)(ReadMacInt32(p + acclSrcRowBytes) ^ ReadMacInt32(p + acclDestRowBytes)) >= 0 &&	// same sign?
		(ReadMacInt32(p + acclTransferMode) == 0 ||												// srcCopy, or a mode drawn here?
		 nqd_blit_mode_ok(p, ReadMacInt32(p + acclTransferMode), ReadMacInt32(p + acclSrcPixelSize))) &&
		(int32)ReadMacInt32(p + 0x15c) > 0) {

		// Yes, set function pointer
		WriteMacInt32(p + acclDrawProc, NativeTVECT(NATIVE_NQD_BITBLT));
		nqd_stat_note(p, ACCL_BITBLT, true, 0);
		return true;
	}
	if (nqd_stats_on) {
		const uint32 depth = ReadMacInt32(p + acclSrcPixelSize), mode = ReadMacInt32(p + acclTransferMode);
		const bool depth_ok = depth >= 8 && depth == ReadMacInt32(p + acclDestPixelSize);
		nqd_stat_note(p, ACCL_BITBLT, false,
			(ReadMacInt32(p + 0x018) + ReadMacInt32(p + 0x128) != 0 ? 1 : 0) | (ReadMacInt32(p + 0x130) != 0 ? 2 : 0) |
			((int32)ReadMacInt32(p + 0x15c) <= 0 ? 4 : 0) |
			((int32)(ReadMacInt32(p + acclSrcRowBytes) ^ ReadMacInt32(p + acclDestRowBytes)) < 0 ? 8 : 0) |
			(depth_ok ? 0 : 16) | (depth_ok && mode != 0 && !nqd_blit_mode_ok(p, mode, depth) ? 32 : 0));
	}
	return false;
}

// Unknown hook
bool NQD_unknown_hook(uint32 arg)
{
	D(bug("accl_unknown_hook %08x\n", arg));
	NQD_set_dirty_area(arg);

	return false;
}

// The hook of an operation that is only watched: OP is its code
bool NQD_op_hook(uint32 arg, int op)
{
	D(bug("accl_op_hook %08x, op %d\n", arg, op));
	NQD_set_dirty_area(arg);
	nqd_stat_note(arg, op, false, 0);
	return false;
}

// Wait for graphics operation to finish
bool NQD_sync_hook(uint32 arg)
{
	D(bug("accl_sync_hook %08x\n", arg));
	return true;
}


/*
 *	Install Native QuickDraw acceleration hooks
 */

void VideoInstallAccel(void)
{
	// Install acceleration hooks
	if (PrefsFindBool("gfxaccel")) {
		D(bug("Video: Installing acceleration hooks\n"));
		uint32 base;

		SheepVar bitblt_hook_info(sizeof(accl_hook_info));
		base = bitblt_hook_info.addr();
		WriteMacInt32(base + 0, NativeTVECT(NATIVE_NQD_BITBLT_HOOK));
		WriteMacInt32(base + 4, NativeTVECT(NATIVE_NQD_SYNC_HOOK));
		WriteMacInt32(base + 8, ACCL_BITBLT);
		NQDMisc(6, bitblt_hook_info.addr());

		SheepVar fillrect_hook_info(sizeof(accl_hook_info));
		base = fillrect_hook_info.addr();
		WriteMacInt32(base + 0, NativeTVECT(NATIVE_NQD_FILLRECT_HOOK));
		WriteMacInt32(base + 4, NativeTVECT(NATIVE_NQD_SYNC_HOOK));
		WriteMacInt32(base + 8, ACCL_FILLRECT);
		NQDMisc(6, fillrect_hook_info.addr());

		for (int op = 0; op < 8; op++) {
			switch (op) {
			case ACCL_BITBLT:
			case ACCL_FILLRECT:
				continue;
			}
			SheepVar unknown_hook_info(sizeof(accl_hook_info));
			base = unknown_hook_info.addr();
			// A hook is not told its operation, so each has a native op of its own
			static const int hook[8] = { 0, NATIVE_NQD_OP_HOOK_1, 0, NATIVE_NQD_OP_HOOK_3, NATIVE_NQD_OP_HOOK_4,
				NATIVE_NQD_OP_HOOK_5, NATIVE_NQD_OP_HOOK_6, NATIVE_NQD_OP_HOOK_7 };
			WriteMacInt32(base + 0, NativeTVECT(hook[op]));
			WriteMacInt32(base + 4, NativeTVECT(NATIVE_NQD_SYNC_HOOK));
			WriteMacInt32(base + 8, op);
			NQDMisc(6, unknown_hook_info.addr());
		}
	}
}
