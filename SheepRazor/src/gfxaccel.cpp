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
#include "nqd_pixels.h"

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
 *
 *  A "rows" line gives the extremes since the last report: the row bytes
 *  of the destinations and of the copies' sources as the record holds them
 *  (a signed 32-bit field each, negative for a copy from the bottom up),
 *  and the longest row asked for, in bytes (the rectangle's width times the
 *  bytes of a pixel).
 *
 *  On widths. A PixMap's rowBytes is 16 bits, the top two of them flags
 *  (0x8000 a PixMap, 0x4000 kept clear), so QuickDraw's own pixel maps have
 *  rows of at most 0x3FFE bytes, and the screens here report no more
 *  (video.cpp, viRowBytes). The record's fields are 32 bits wide and are
 *  read so. The length of a row to draw, width times pixel bytes, is worked
 *  out in an int: upstream kept it in the int16 that held the width, which
 *  wraps from 32768 bytes on (8192 pixels at 32 bits). No pixel map
 *  QuickDraw can describe has such rows, so nothing depends on the wider
 *  type; it only takes a wrap to a negative length out of the fills.
 *  tests/gfxaccel draws rows on both sides of 32767 bytes.
 */

static int nqd_stats_on = -1;
struct nqd_stat { uint64 calls, pixels; };
static std::map<uint64, nqd_stat> nqd_stats;
static std::chrono::steady_clock::duration nqd_native_time;
static std::chrono::steady_clock::time_point nqd_last_report;
struct nqd_range {
	int32 lo, hi;
	bool any;
	void note(int32 v) { if (!any || v < lo) lo = v; if (!any || v > hi) hi = v; any = true; }
};
static nqd_range nqd_dest_rows, nqd_src_rows, nqd_row_lengths;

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
	nqd_dest_rows.note((int32)ReadMacInt32(p + acclDestRowBytes));
	if (copy)
		nqd_src_rows.note((int32)ReadMacInt32(p + acclSrcRowBytes));
	nqd_row_lengths.note(w * (int32)((ReadMacInt32(p + acclDestPixelSize) + 7) / 8));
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
	if (nqd_dest_rows.any)
		fprintf(stderr, "nqd-stats: rows: destination row bytes %d to %d, source %d to %d, longest row %d bytes\n",
			(int)nqd_dest_rows.lo, (int)nqd_dest_rows.hi, (int)nqd_src_rows.lo, (int)nqd_src_rows.hi, (int)nqd_row_lengths.hi);
	nqd_dest_rows.any = nqd_src_rows.any = nqd_row_lengths.any = false;
	nqd_src_rows.lo = nqd_src_rows.hi = 0;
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

// A rectangle of the hooks' record, relative to its pixel map's bounds
struct nqd_rect {
	int16 x, y, width, height;
};

static inline nqd_rect nqd_get_rect(uint32 p, uint32 rect, uint32 bounds)
{
	nqd_rect r;
	r.x = (int16)ReadMacInt16(p + rect + 2) - (int16)ReadMacInt16(p + bounds + 2);
	r.y = (int16)ReadMacInt16(p + rect + 0) - (int16)ReadMacInt16(p + bounds + 0);
	r.width = (int16)ReadMacInt16(p + rect + 6) - (int16)ReadMacInt16(p + rect + 2);
	r.height = (int16)ReadMacInt16(p + rect + 4) - (int16)ReadMacInt16(p + rect + 0);
	return r;
}

static inline nqd_rect nqd_dest_rect(uint32 p)
{
	return nqd_get_rect(p, acclDestRect, acclDestBoundsRect);
}

// Pass-through dirty areas to redraw functions
static inline void NQD_set_dirty_area(uint32 p)
{
	if (ReadMacInt32(p + acclDestBaseAddr) == screen_base) {
		const nqd_rect r = nqd_dest_rect(p);
		video_set_dirty_area(r.x, r.y, r.width, r.height);
	}
}


/*
 *	Rectangle filling (the pixel work is in nqd_pixels.h)
 */

void NQD_fillrect(uint32 p)
{
	D(bug("accl_fillrect %08x\n", p));
	nqd_timer tm;

	// Get filling parameters
	const nqd_rect r = nqd_dest_rect(p);
	uint32 color = htonl(ReadMacInt32(p + acclPenMode) == 8 ? ReadMacInt32(p + acclForePen) : ReadMacInt32(p + acclBackPen));
	D(bug(" dest X %d, dest Y %d\n", r.x, r.y));
	D(bug(" width %d, height %d\n", r.width, r.height));
	D(bug(" bytes_per_row %d color %08x\n", (int32)ReadMacInt32(p + acclDestRowBytes), color));

	// And perform the fill
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclDestPixelSize));
	const int dest_row_bytes = (int32)ReadMacInt32(p + acclDestRowBytes);
	uint8 *dest = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (r.y * dest_row_bytes) + (r.x * bpp));
	nqd_fill_rect(dest, dest_row_bytes, bpp, r.width, r.height, color);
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
 *  Rectangle inversion: of the colour bits only, as QuickDraw does it. (The
 *  bits above the colour used to be inverted as well.)
 */

void NQD_invrect(uint32 p)
{
	D(bug("accl_invrect %08x\n", p));
	nqd_timer tm;

	// Get inversion parameters
	const nqd_rect r = nqd_dest_rect(p);
	D(bug(" dest X %d, dest Y %d\n", r.x, r.y));
	D(bug(" width %d, height %d, bytes_per_row %d\n", r.width, r.height, (int32)ReadMacInt32(p + acclDestRowBytes)));

	//!!?? pen_mode == 14

	// And perform the inversion
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclDestPixelSize));
	const int dest_row_bytes = (int32)ReadMacInt32(p + acclDestRowBytes);
	uint8 *dest = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (r.y * dest_row_bytes) + (r.x * bpp));
	nqd_invert_rect(dest, dest_row_bytes, bpp, r.width, r.height);
}


/*
 *	Isomorphic rectangle blitting: srcCopy, and the modes nqd_pixels.h draws
 */

// Can NQD_bitblt draw this mode at this depth? (Not srcCopy, which the hook takes first)
static bool nqd_blit_mode_ok(uint32 p, int mode, int depth)
{
	if (!nqd_mode_drawn(mode, depth))
		return false;
	if (depth != 8)
		return true;
	// Pixel values mean the same in both pixel maps only with one colour table
	const uint32 src_table = ReadMacInt32(p + acclSrcPMTable), dest_table = ReadMacInt32(p + acclDestPMTable);
	if (src_table == dest_table)
		return true;
	if (src_table == 0 || dest_table == 0)
		return false;
	const uint32 src_ctab = ReadMacInt32(src_table), dest_ctab = ReadMacInt32(dest_table);
	return src_ctab != 0 && dest_ctab != 0 && ReadMacInt32(src_ctab) == ReadMacInt32(dest_ctab);	// ctSeed
}

void NQD_bitblt(uint32 p)
{
	D(bug("accl_bitblt %08x\n", p));
	nqd_timer tm;

	// Get blitting parameters
	const nqd_rect s = nqd_get_rect(p, acclSrcRect, acclSrcBoundsRect);	// only its place: the size is the destination's
	const nqd_rect d = nqd_dest_rect(p);
	D(bug(" src addr %08x, dest addr %08x\n", ReadMacInt32(p + acclSrcBaseAddr), ReadMacInt32(p + acclDestBaseAddr)));
	D(bug(" src X %d, src Y %d, dest X %d, dest Y %d\n", s.x, s.y, d.x, d.y));
	D(bug(" width %d, height %d\n", d.width, d.height));

	// And perform the blit: from the top with positive row bytes, else from the bottom
	const int bpp = bytes_per_pixel(ReadMacInt32(p + acclSrcPixelSize));
	const int mode = ReadMacInt32(p + acclTransferMode);
	const bool down = (int32)ReadMacInt32(p + acclSrcRowBytes) > 0;
	const int src_row_bytes = down ? (int32)ReadMacInt32(p + acclSrcRowBytes) : -(int32)ReadMacInt32(p + acclSrcRowBytes);
	const int dst_row_bytes = down ? (int32)ReadMacInt32(p + acclDestRowBytes) : -(int32)ReadMacInt32(p + acclDestRowBytes);
	const int first_src_Y = down ? s.y : s.y + d.height - 1, first_dest_Y = down ? d.y : d.y + d.height - 1;
	uint8 *src = Mac2HostAddr(ReadMacInt32(p + acclSrcBaseAddr) + (first_src_Y * src_row_bytes) + (s.x * bpp));
	uint8 *dst = Mac2HostAddr(ReadMacInt32(p + acclDestBaseAddr) + (first_dest_Y * dst_row_bytes) + (d.x * bpp));
	const int src_step = down ? src_row_bytes : -src_row_bytes, dst_step = down ? dst_row_bytes : -dst_row_bytes;
	// The pen holds the background pixel, repeated to 32 bits
	nqd_blit_rect(mode, Mac2HostAddr(p + acclBackPen), src, dst, src_step, dst_step, bpp, d.width, d.height);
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

// Why NQD_bitblt cannot draw this copy: the "why" bits of SS_NQD_STATS, 0
// when it can. The transfer mode is looked at only when everything else
// passes, or (with ALL) for the statistics
static int nqd_bitblt_refusal(uint32 p, bool all)
{
	const uint32 depth = ReadMacInt32(p + acclSrcPixelSize), mode = ReadMacInt32(p + acclTransferMode);
	const bool depth_ok = depth >= 8 && depth == ReadMacInt32(p + acclDestPixelSize);
	int why = (ReadMacInt32(p + 0x018) + ReadMacInt32(p + 0x128) != 0 ? 1 : 0) | (ReadMacInt32(p + 0x130) != 0 ? 2 : 0) |
		((int32)ReadMacInt32(p + 0x15c) <= 0 ? 4 : 0) |
		((int32)(ReadMacInt32(p + acclSrcRowBytes) ^ ReadMacInt32(p + acclDestRowBytes)) < 0 ? 8 : 0) |	// row bytes of different signs
		(depth_ok ? 0 : 16);
	if ((why == 0 || all) && depth_ok && mode != 0 && !nqd_blit_mode_ok(p, mode, depth))
		why |= 32;
	return why;
}

bool NQD_bitblt_hook(uint32 p)
{
	D(bug("accl_draw_hook %08x\n", p));
	NQD_set_dirty_area(p);

	// Check if we can accelerate this bitblt
	const int why = nqd_bitblt_refusal(p, nqd_stats_on != 0);
	if (why == 0) {
		// Yes, set function pointer
		WriteMacInt32(p + acclDrawProc, NativeTVECT(NATIVE_NQD_BITBLT));
		nqd_stat_note(p, ACCL_BITBLT, true, 0);
		return true;
	}
	if (nqd_stats_on)
		nqd_stat_note(p, ACCL_BITBLT, false, why);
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

// Tell QuickDraw the hook of one operation. A hook is not told its
// operation, so each has a native op of its own
static void nqd_install_hook(int op, int native_hook)
{
	SheepVar hook_info(sizeof(accl_hook_info));
	const uint32 base = hook_info.addr();
	WriteMacInt32(base + 0, NativeTVECT(native_hook));
	WriteMacInt32(base + 4, NativeTVECT(NATIVE_NQD_SYNC_HOOK));
	WriteMacInt32(base + 8, op);
	NQDMisc(6, hook_info.addr());
}

void VideoInstallAccel(void)
{
	// Install acceleration hooks
	if (PrefsFindBool("gfxaccel")) {
		D(bug("Video: Installing acceleration hooks\n"));

		// The two operations drawn here first, then the ones only watched
		nqd_install_hook(ACCL_BITBLT, NATIVE_NQD_BITBLT_HOOK);
		nqd_install_hook(ACCL_FILLRECT, NATIVE_NQD_FILLRECT_HOOK);
		static const int watched[][2] = {
			{ 1, NATIVE_NQD_OP_HOOK_1 }, { 3, NATIVE_NQD_OP_HOOK_3 }, { 4, NATIVE_NQD_OP_HOOK_4 },
			{ 5, NATIVE_NQD_OP_HOOK_5 }, { 6, NATIVE_NQD_OP_HOOK_6 }, { 7, NATIVE_NQD_OP_HOOK_7 }
		};
		for (size_t i = 0; i < sizeof(watched) / sizeof(watched[0]); i++)
			nqd_install_hook(watched[i][0], watched[i][1]);
	}
}
