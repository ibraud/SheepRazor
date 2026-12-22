/*
 *  video_sdl3.cpp - Video/graphics emulation, SDL 3.x specific stuff
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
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

/*
 *  NOTES:
 *    The Ctrl key works like a qualifier for special actions:
 *      Ctrl-Tab = suspend DGA mode (TODO)
 *      Ctrl-Esc = emergency quit
 *      Ctrl-F1 = mount floppy
 *      Ctrl-F5 = grab mouse (in windowed mode)
 *
 *  FIXMEs and TODOs:
 *  - Windows requires an extra mouse event to update the actual cursor image?
 *  - Ctr-Tab for suspend/resume but how? SDL does not support that for non-Linux
 *  - Ctrl-Fn doesn't generate SDL_KEYDOWN events (SDL bug?)
 *  - Mouse acceleration, there is no API in SDL yet for that
 *  - Gamma tables support is likely to be broken here
 *    (SheepRazor: the guest's ramp is applied to its pixels, see gamma_lut)
 *  - Events processing is bound to the general emulation thread as SDL requires
 *    to PumpEvents() within the same thread as the one that called SetVideoMode().
 *    Besides, there can't seem to be a way to call SetVideoMode() from a child thread.
 *  - Backport hw cursor acceleration to Basilisk II?
 *  - Factor out code
 */

#include <mutex>
#include "sysdeps.h"

#include "my_sdl.h"
#if SDL_VERSION_ATLEAST(3, 0, 0)

#include <errno.h>
#include <atomic>
#include <vector>
#include <string>
#include <math.h>

#ifdef SDL_PLATFORM_MACOS
#include "utils_macosx.h"
#endif
#ifdef __APPLE__
#include <mach/mach.h>		// task_info(), for SS_FRAME_STATS's page fault count
#endif

#ifdef WIN32
#include <malloc.h> /* alloca() */
#endif

#include <cpu_emulation.h>
#include "main.h"
#include "adb.h"
#include "macos_util.h"
#include "prefs.h"
#include "user_strings.h"
#include "video.h"
#include "video_defs.h"
#include "video_blit.h"
#include "frame_convert.h"
#include "vm_alloc.h"
#include "cdrom.h"
#ifdef SHEEPSHAVER
#include "gamepad.h"
#endif

#define DEBUG 0
#include "debug.h"

#define CODE_INVALID -1
#define CODE_HOTKEY  -2

void make_window_transparent(SDL_Window *window);
void set_mouse_ignore(SDL_Window *window, int flag);

// SDL 3.2's headers do not define SDL_RESTRICT (Debian 13 has 3.2.10)
#ifndef SDL_RESTRICT
#if defined(__GNUC__) || defined(__clang__)
#define SDL_RESTRICT __restrict__
#else
#define SDL_RESTRICT
#endif
#endif

#ifdef SHEEPSHAVER
#include "seamless.h"			// SheepRazor: window mode's guest hook too (VideoVBL)
#endif
#ifdef ENABLE_SEAMLESS
#include "testctl.h"
#include "seamless_host.h"
void seamless_setup_overlay(SDL_Window *window);
int seamless_host_menubar_height(void);
#ifdef SDL_PLATFORM_MACOS
bool seamless_window_on_active_space(SDL_Window *window);
#else
static bool seamless_window_on_active_space(SDL_Window *) { return false; }
#endif
bool seamless_app_active(void);
static int seamless_top = 0;					// Rows of the overlay above the guest screen's first row

// Where the guest screen is on the host: the display it is on (x, y, in
// host coordinates), the rows at the top it leaves to the host menu bar,
// and its size. Everything that places or sizes something on the host
// takes it from here.
struct SeamlessLayout {
	int x, y;			// Top left of the display
	int top;			// Rows left out above the guest screen
	int w, h;			// Size of the guest screen
	bool fast;			// The display refreshes at 100 Hz or more
	bool same(const SeamlessLayout &o) const { return x == o.x && y == o.y && top == o.top && w == o.w && h == o.h && fast == o.fast; }
};
static SeamlessLayout seamless_layout = { 0, 0, 0, 0, 0, false };	// In use
static SeamlessLayout seamless_next;			// Asked of the guest, in use once it has switched
static bool seamless_next_valid = false;
static int seamless_next_age = 0;				// Ticks since it was asked
static SeamlessLayout seamless_fake;			// From testctl, in place of the real display
static bool seamless_fake_on = false;
static volatile bool seamless_displays_changed = false;	// A display event came in
static bool seamless_read_layout(SeamlessLayout &l);
const int SEAMLESS_GUEST_MBAR = 20;				// Menu bar height of the guest
// More than one guest display (SheepShaver, prefs item "displays"). The
// seamless code then works on a canvas: a copy of every display's frame,
// laid out as the guest has the displays arranged. With one display there
// is no canvas and everything is taken from the host surface as before.
struct SeamlessExtra {
	int index;					// 1..3, as the video driver numbers them
	int x, y, w, h;				// On the canvas
	uint32 base;				// Its frame buffer (guest address)
	int host_x, host_y;			// Host position of its top left corner
	int host_top;				// Rows of the host display above it
	int depth_mode;				// APPLE_1_BIT to APPLE_32_BIT
	int row_bytes;				// Of its frame buffer
};
// (all of it int-sized: entries are compared with memcmp)
static std::vector<uint32> seamless_canvas;		// Bytes A,R,G,B in memory, as the guest has them at millions of colours
static int seamless_cw = 0, seamless_ch = 0;	// Its size
static int seamless_mx = 0, seamless_my = 0;	// Where the main display is on it
static int seamless_cmw = 0, seamless_cmh = 0;	// The size of the main display it was laid out for
static bool seamless_canvas_stale = false;		// Copy all of the main display at the next frame
static uint32 seamless_canvas_layouts = 0;		// Times the canvas has been laid out
static std::vector<SeamlessExtra> seamless_extras;
// A display after the first at fewer than millions of colours is converted
// to the canvas's form. Its frame as last converted is kept, to find the
// rows and bytes that have changed since.
struct SeamlessShadow {
	std::vector<uint8> raw;		// The frame buffer's rows
	uint32 layout;				// seamless_canvas_layouts when they were taken
	uint32 pal_gen;				// The display's colours then (VideoExtraColours)
	uint32 pal[256];			// Those colours, in the canvas's form
};
static SeamlessShadow seamless_shadow[4];		// By display index
struct SeamlessFakeDisplay { int on; int x, y, w, h, top; };	// on: 0 the real one, 1 this one, 2 none
static SeamlessFakeDisplay seamless_fake_extra[4];	// From testctl, in place of a real host display
static void seamless_update_displays(void);
static bool seamless_pointer_extra(float gx, float gy, int &x, int &y);

// The emulator's main thread never goes back to the host's event loop, so
// what the host's own calls leave for "later" release is never released
// unless a pool is put round them here. A host window that was closed
// stayed alive that way (seen in the window list, 2026-12-08).
#ifdef SDL_PLATFORM_MACOS
extern "C" void *objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void *pool);
struct SeamlessPool {
	void *pool;
	SeamlessPool() : pool(objc_autoreleasePoolPush()) {}
	~SeamlessPool() { objc_autoreleasePoolPop(pool); }
};
#else
struct SeamlessPool {};
#endif

static bool seamless_mode = false;				// Flag: "screen seamless" selected
static bool seamless_per_window = false;		// Flag: one host window per guest window
static int seamless_px = -1, seamless_py = -1;	// Host pointer in guest coordinates
static void seamless_tick(void);
static void seamless_follow_display(int space_w, int space_h);
static void seamless_host_frame(bool have_dirty);
static void seamless_feed_pointer(void);
static bool seamless_pointer_on_guest(void);
static bool seamless_swallowed[8];		// Button presses not passed to the guest
static volatile bool seamless_shape_reset = false;	// Set the overlay's shape afresh at the next redraw
static volatile bool seamless_shape_fill = false;	// The overlay's shape is new and still to be written
static volatile bool seamless_shape_whole = false;	// The overlay's shape is solid all over (button held, menu open)
static uint32 seamless_size_id = 0;		// The resolution the size of the display; others offered are smaller standard ones
// Program mode: the guest's main display is at one of those smaller sizes,
// a program's (a game at 640x480, say). The overlay stays the display's
// size, and shows the guest screen scaled to fit, aspect kept, in desktop
// mode; per-window host windows are held back (seamless::program_mode).
// Set where the frame is set up (init_sdl_video), read on every thread.
static std::atomic<bool> seamless_program(false);
// Is the overlay's shape to be solid all over (it takes the mouse everywhere
// while the button is held or a menu is open, and in program mode, where the
// guest screen is all the program's)? Not on Windows, where the shape is the
// window's region and decides what shows as well: solid, the overlay would
// show its transparent pixels over the whole display. A drag there goes on
// reaching us through SDL's mouse capture.
static bool seamless_shape_held(void)
{
#ifdef SDL_PLATFORM_WINDOWS
	return false;
#else
	return seamless::GuestButtonDown() || seamless::MenuOpen() || seamless_program;
#endif
}
static bool seamless_fast_refresh = false;	// Redraw the host side at 120 Hz
static bool seamless_program_desktop = false;	// Desktop mode was turned on for it (main thread)
static bool seamless_confined = false;		// The pointer is kept to the guest screen (seamless_confine_pointer)
static SDL_Rect seamless_confined_rect = { 0, 0, 0, 0 };
static volatile bool seamless_present_pending = false;	// The redraw thread asks the emulation thread to present
static bool seamless_present_only = false;	// A present between two ticks is under way
static bool seamless_f2_hotkey = false;		// F2 went down as a hotkey; swallow its release
#endif
static bool f5_hotkey = false;				// F5 went down as the mouse grab hotkey; swallow its release
// SheepRazor: a host right-click is passed on as Control-click (prefs
// "rightclick"), in window mode and seamless mode alike, so these are not
// under ENABLE_SEAMLESS. See VideoRightButton.
static std::mutex right_click_lock;			// The queue is filled from the event loop and the test channel, and run at each VBL
static bool right_ctrl_held = false;		// A right button press is being passed on as Control-click
static std::vector<int> right_click_queue;	// Its steps, one per VBL: 1 Control down, 2 button down, 3 button up, 4 Control up, 0 wait

// Supported video modes
using std::vector;
static vector<VIDEO_MODE> VideoModes;

// Display types
#ifdef SHEEPSHAVER
enum {
	DISPLAY_WINDOW = DIS_WINDOW,					// windowed display
	DISPLAY_SCREEN = DIS_SCREEN,					// fullscreen display
	DISPLAY_CHROMAKEY = DIS_CHROMAKEY
};
extern int display_type;							// See enum above
#else
enum {
	DISPLAY_WINDOW,									// windowed display
	DISPLAY_SCREEN,									// fullscreen display
	DISPLAY_CHROMAKEY
};
static int display_type = DISPLAY_WINDOW;			// See enum above
#endif

// Constants
#if defined(SDL_PLATFORM_MACOS) || defined(WIN32)
const char KEYCODE_FILE_NAME[] = "keycodes";
const char KEYCODE_FILE_NAME2[] = "BasiliskII_keycodes";
#else
const char KEYCODE_FILE_NAME[] = DATADIR "/keycodes";
const char KEYCODE_FILE_NAME2[] = DATADIR "/BasiliskII_keycodes";
#endif


// Global variables
static uint32 frame_skip;							// Prefs items
// SheepRazor: frames are compared less often once they have stayed the same,
// with no host input, for 10 seconds. Input, a picture written by OpenGL or
// RAVE, or a change found brings back a compare at every refresh. (After a
// quarter of a second, as first made, motion the guest started on its own
// after a short pause could come up to 67 ms late.)
static SDL_AtomicInt host_input_count;			// Batches of host events handled (handle_events)
const uint64 QUIET_AFTER_USEC = 10000000;		// Time with nothing new before slowing down
const uint32 QUIET_COMPARE_HZ = 15;				// Compares a second while nothing changes

// SheepRazor: pictures the host writes into the guest frame (OpenGL, RAVE).
// Odd while one is being written; a write adds 2.
static std::atomic<uint32> frame_write_seq(0);

struct QuietCompare {							// One per frame compared, used by one thread
	uint64 since = 0;							// Last change, input or picture written; 0 before the first compare
	uint64 last = 0;
	int input = 0;
	uint32 writes = 0;

	// Is a compare due now?
	bool due(void)
	{
		const uint64 now = GetTicks_usec();
		if (since == 0)
			since = now;
		const int in = SDL_GetAtomicInt(&host_input_count);
		if (in != input) {
			input = in;
			since = now;
		}
		const uint32 w = frame_write_seq.load();
		if (w != writes) {
			writes = w;
			since = now;
		}
		if (now - since >= QUIET_AFTER_USEC && now - last < 1000000 / QUIET_COMPARE_HZ)
			return false;
		last = now;
		return true;
	}

	void result(bool changed)
	{
		if (changed)
			since = GetTicks_usec();
	}

	// Are compares few now (after due())?
	bool slow(void) const
	{
		return last - since >= QUIET_AFTER_USEC;
	}
};

// SheepRazor: SS_FRAME_STATS=1 prints to standard error, every 5 seconds,
// what putting guest frames on the host costs on each thread: events a
// second, and milliseconds a second spent. For diagnosis.
namespace frame_stats {
enum {
	VBL, PRESENT, LOCK_WAIT, CONVERT, UPLOAD, CLEAR, RENDER, RENDER_PRESENT, FB_LOCK, VBL_SERVICE,	// Emulation thread
	REFRESH, EVENTS, COMPARE,			// Redraw thread
	GL_READ, FRAME_WRITE,				// Emulation thread: OpenGL's read-back, writes into the guest frame
	UP_LOCK, UP_COPY, UP_UNLOCK,		// Emulation thread: the parts of UPLOAD
	PUMP, RANKS,						// Emulation thread: SDL_PumpEvents, the host window order (seamless)
	HOST_FRAME, HOST_WIN,				// Emulation thread, seamless: the host windows' pixels; of that, each window drawn
	N
};
static const char *const names[N] = {
	"vbl", "present", "lockwait", "convert", "upload", "clear", "render", "renderpresent", "fblock", "vblservice",
	"refresh", "events", "compare",
	"glread", "framewrite",
	"uplock", "upcopy", "upunlock",
	"pump", "ranks",
	"hostframe", "hostwin"
};
static std::atomic<int> on(-1);					// Read from several threads; -1 until SS_FRAME_STATS is read
static std::atomic<uint64> count[N], ns[N];
static std::atomic<uint64> upload_bytes, upload_faults, compare_bytes, compares_changed;
static std::atomic<uint64> torn_compares, torn_uploads, uploads_same, writes_skipped;
static std::atomic<uint64> compares_deferred;		// Compares put off while a picture was being written
static std::atomic<uint64> compares_waited, wait_us;	// Compares that waited for a write to end, and their waits
static std::atomic<uint64> wait_us_max;			// The longest wait, ended or not
static std::atomic<bool> pending_torn;
static std::atomic<uint32> compared_writes;		// Writes finished before the last changed compare
static std::atomic<uint64> first_write_end;		// End of the first write since the last compare, 0 if none
static std::atomic<uint64> write_lat_n, write_lat_ns, write_lat_max;	// From a write's end to the end of the compare after it
static std::atomic<uint64> compare_range;			// Bytes of the frame the compares looked at (each against the copy)
static std::atomic<uint64> host_win_bytes;			// Seamless: bytes given to the host windows' textures

static inline bool enabled(void)
{
	int o = on.load(std::memory_order_relaxed);
	if (o < 0) {
		const char *e = getenv("SS_FRAME_STATS");
		o = e && *e && strcmp(e, "0") != 0;
		on.store(o, std::memory_order_relaxed);
	}
	return o > 0;
}
static inline uint64 now(void) { return enabled() ? SDL_GetTicksNS() : 0; }
static inline void add(int k, uint64 since)
{
	if (since) {
		count[k].fetch_add(1, std::memory_order_relaxed);
		ns[k].fetch_add(SDL_GetTicksNS() - since, std::memory_order_relaxed);
	}
}
struct Timer {
	int k; uint64 t0;
	Timer(int k_) : k(k_), t0(now()) {}
	~Timer() { add(k, t0); }
};

// Redraw thread, the only one to set it: the longest wait for a write
static void wait_max(uint64 us)
{
	if (us > wait_us_max.load(std::memory_order_relaxed))
		wait_us_max.store(us, std::memory_order_relaxed);
}

// Redraw thread: a compare put off, a picture still being written after
// waiting us microseconds
static void write_skip(uint64 us)
{
	if (enabled()) {
		compares_deferred.fetch_add(1, std::memory_order_relaxed);
		wait_max(us);
	}
}

// Redraw thread: a compare that waited us microseconds for a write to end
static void write_wait(uint64 us)
{
	if (enabled()) {
		compares_waited.fetch_add(1, std::memory_order_relaxed);
		wait_us.fetch_add(us, std::memory_order_relaxed);
		wait_max(us);
	}
}

// Emulation thread: a write into the guest frame has ended
static void written(void)
{
	if (!enabled())
		return;
	uint64 none = 0;
	first_write_end.compare_exchange_strong(none, SDL_GetTicksNS());
}

// Redraw thread: one compare done, begun at t0; s0, s1 = frame_write_seq
// before and after
static void compared(bool changed, uint64 t0, uint32 s0, uint32 s1, uint64 bytes)
{
	if (!enabled())
		return;
	uint64 w = first_write_end;
	if (w && w <= t0 && first_write_end.compare_exchange_strong(w, 0)) {	// A write ended before this compare began
		const uint64 lat = SDL_GetTicksNS() - w;
		write_lat_n.fetch_add(1, std::memory_order_relaxed);
		write_lat_ns.fetch_add(lat, std::memory_order_relaxed);
		uint64 m = write_lat_max;
		while (lat > m && !write_lat_max.compare_exchange_weak(m, lat))
			;
	}
	if (!changed)
		return;
	compares_changed.fetch_add(1, std::memory_order_relaxed);
	compare_bytes.fetch_add(bytes, std::memory_order_relaxed);
	if ((s0 & 1) || s0 != s1) {		// A write went on during the compare
		torn_compares.fetch_add(1, std::memory_order_relaxed);
		pending_torn = true;
	}
	compared_writes = s1 >> 1;
}

// Page faults so far, in the whole process (0 when off or not counted here)
static uint64 faults(void)
{
#ifdef __APPLE__
	if (!enabled())
		return 0;
	task_events_info_data_t info;
	mach_msg_type_number_t n = TASK_EVENTS_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&info, &n) == KERN_SUCCESS)
		return (uint32)info.faults;
#endif
	return 0;
}

// Emulation thread: a texture upload of the given size; faults0 = faults()
// before it
static void uploaded(uint64 bytes, uint64 faults0)
{
	if (!enabled())
		return;
	upload_bytes.fetch_add(bytes, std::memory_order_relaxed);
	if (faults0)
		upload_faults.fetch_add((uint32)(faults() - faults0), std::memory_order_relaxed);
	if (pending_torn.exchange(false))
		torn_uploads.fetch_add(1, std::memory_order_relaxed);
	static uint32 last = 0;
	const uint32 w = compared_writes;
	if (w == last)
		uploads_same.fetch_add(1, std::memory_order_relaxed);
	else if (w - last > 1)
		writes_skipped.fetch_add(w - last - 1, std::memory_order_relaxed);
	last = w;
}

// Redraw thread: print what was counted, every 5 seconds
static void report(void)
{
	if (!enabled())
		return;
	static uint64 last = 0;
	const uint64 t = SDL_GetTicksNS();
	if (!last) {
		last = t;
		return;
	}
	if (t - last < 5000000000ULL)
		return;
	const double s = (t - last) / 1e9;
	last = t;
	std::string line;
	char buf[160];
	snprintf(buf, sizeof(buf), "frame-stats at %.0fs, over %.1fs:", t / 1e9, s);
	line += buf;
	const uint64 uploads = count[UPLOAD].load(std::memory_order_relaxed);
	for (int k = 0; k < N; k++) {
		const uint64 n = count[k].exchange(0), d = ns[k].exchange(0);
		if (!n)
			continue;
		snprintf(buf, sizeof(buf), " %s %.1f/s %.2fms/s(%.0fus)", names[k], n / s, d / 1e6 / s, d / 1e3 / n);
		line += buf;
	}
	snprintf(buf, sizeof(buf), " | upload %.1fMB/s compare-copied %.1fMB/s changed %.1f/s torn-compares %.1f/s torn-uploads %.1f/s uploads-no-new-write %.1f/s writes-never-uploaded %.1f/s",
		upload_bytes.exchange(0) / 1e6 / s, compare_bytes.exchange(0) / 1e6 / s, compares_changed.exchange(0) / s,
		torn_compares.exchange(0) / s, torn_uploads.exchange(0) / s, uploads_same.exchange(0) / s, writes_skipped.exchange(0) / s);
	line += buf;
	const uint64 waited = compares_waited.exchange(0), waited_us = wait_us.exchange(0);
	snprintf(buf, sizeof(buf), " compares-waited %.1f/s (%.2fms) compares-deferred %.1f/s wait-max %.2fms",
		waited / s, waited ? waited_us / 1e3 / waited : 0.0, compares_deferred.exchange(0) / s, wait_us_max.exchange(0) / 1e3);
	line += buf;
	const uint64 uf = upload_faults.exchange(0);
	if (uploads) {
		snprintf(buf, sizeof(buf), " | upload-faults %.1f/upload", (double)uf / uploads);
		line += buf;
	}
	snprintf(buf, sizeof(buf), " | compared %.0fMB/s host-windows %.1fMB/s",
		compare_range.exchange(0) / 1e6 / s, host_win_bytes.exchange(0) / 1e6 / s);
	const std::string compared_part = buf;
	const uint64 ln = write_lat_n.exchange(0), lns = write_lat_ns.exchange(0), lmax = write_lat_max.exchange(0);
	if (ln) {
		snprintf(buf, sizeof(buf), " | write-to-compare %.1f/s mean %.1fms max %.1fms", ln / s, lns / 1e6 / ln, lmax / 1e6);
		line += buf;
	}
	line += compared_part;
	fprintf(stderr, "%s\n", line.c_str());
}
}

// The host is about to write a picture into the guest frame, or has written it
void VideoFrameWriteBegin(void)
{
	frame_write_seq.fetch_add(1);
}

void VideoFrameWriteEnd(uint64 since)
{
	frame_write_seq.fetch_add(1);
	frame_stats::add(frame_stats::FRAME_WRITE, since);
	frame_stats::written();
}

uint64 VideoStatsNow(void) { return frame_stats::now(); }
void VideoStatsGLRead(uint64 since) { frame_stats::add(frame_stats::GL_READ, since); }
void VideoStatsPump(uint64 since) { frame_stats::add(frame_stats::PUMP, since); }
void VideoStatsRanks(uint64 since) { frame_stats::add(frame_stats::RANKS, since); }
void VideoStatsHostWin(uint64 since, uint64 bytes)
{
	frame_stats::add(frame_stats::HOST_WIN, since);
	if (since)
		frame_stats::host_win_bytes.fetch_add(bytes, std::memory_order_relaxed);
}
int VideoHostInputCount(void) { return SDL_GetAtomicInt(&host_input_count); }

static int16 mouse_wheel_mode;
static int16 mouse_wheel_lines;
static bool mouse_wheel_reverse;

static uint8 *the_buffer = NULL;					// Mac frame buffer (where MacOS draws into)
static uint8 *the_buffer_copy = NULL;				// Copy of Mac frame buffer (for refreshed modes)
static uint32 the_buffer_size;						// Size of allocated the_buffer

static bool redraw_thread_active = false;			// Flag: Redraw thread installed
#ifndef USE_CPU_EMUL_SERVICES
static volatile bool redraw_thread_cancel;			// Flag: Cancel Redraw thread
static SDL_Thread *redraw_thread = NULL;			// Redraw thread
static volatile bool thread_stop_req = false;
static volatile bool thread_stop_ack = false;		// Acknowledge for thread_stop_req
#endif

#if defined(SHEEPSHAVER) && !defined(USE_CPU_EMUL_SERVICES)
// SheepRazor: in window mode the redraw thread compares the frame a set time
// after VideoVBL has presented, not on its own 60 Hz timer. VBLs come about
// 60.1 times a second, so on the timer the compare drifted through the whole
// frame. When it fell just before the guest drew, the picture was compared
// only after the next VBL's present, and was often replaced before it was
// shown. With a guest drawing just after its VBL, 10 to 17% of frames were
// never shown on the timer, and 0.3 to 1.3% with the compare 4 ms after the
// present; 8 ms did no better than the timer. In one run with a writer on
// its own clock, writes just after the compare (6 to 10 ms after the VBL)
// were lost more often than on the timer, and those elsewhere less often;
// present_repeat_check below covers those. SS_FRAME_WAKE=timer keeps the timer.
static SDL_Semaphore *vbl_wake_sem = NULL;			// VideoVBL has presented (kept for the process's life)
static const int VBL_WAKE_OFFSET = 4000;			// From that present to the compare, in us
static const int VBL_WAKE_TIMEOUT = 20;				// No VBL for this long (ms): compare anyway

static bool vbl_wake_on(void)
{
	if (!vbl_wake_sem || display_type != DISPLAY_WINDOW)
		return false;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		return false;
#endif
	return true;
}
#endif

#ifdef ENABLE_VOSF
static bool use_vosf = false;						// Flag: VOSF enabled
#else
static const bool use_vosf = false;					// VOSF not possible
#endif

static bool ctrl_down = false;						// Flag: Ctrl key pressed (for use with hotkeys)
static bool opt_down = false;						// Flag: Opt/Alt key pressed (for use with hotkeys)
static bool cmd_down = false;						// Flag: Cmd/Super/Win key pressed (for use with hotkeys)
static bool quit_full_screen = false;				// Flag: DGA close requested from redraw thread
static bool emerg_quit = false;						// Flag: Ctrl-Esc pressed, emergency quit requested from MacOS thread
static bool emul_suspended = false;					// Flag: Emulator suspended

static bool classic_mode = false;					// Flag: Classic Mac video mode

static bool use_keycodes = false;					// Flag: Use keycodes rather than keysyms
static int keycode_table[256];						// X keycode -> Mac keycode translation table

// SDL variables
SDL_Window * sdl_window = NULL;				        // Wraps an OS-native window
static SDL_Surface * host_surface = NULL;			// Surface in host-OS display format
static SDL_Surface * guest_surface = NULL;			// Surface in guest-OS display format
static SDL_Renderer * sdl_renderer = NULL;			// Handle to SDL2 renderer
static SDL_ThreadID sdl_renderer_thread_id = 0;		// Thread ID where the SDL_renderer was created, and SDL_renderer ops should run (for compatibility w/ d3d9)
static SDL_Texture * sdl_texture = NULL;			// Handle to a GPU texture, with which to draw guest_surface to
static SDL_Rect sdl_update_video_rect = {0,0,0,0};  // Union of all rects to update, when updating sdl_texture
static SDL_Mutex * sdl_update_video_mutex = NULL;   // Mutex to protect sdl_update_video_rect
#ifdef ENABLE_SEAMLESS
// Seamless mode: the union of all rects to update since seamless_tick() last
// asked, under the same mutex. It bounds the frame compare made while the
// mouse button is held (seamless::Update).
static SDL_Rect seamless_changed_rect = {0,0,0,0};
// The same for the canvas of several displays: the union of what
// seamless_host_frame() has written into it since the tick last asked.
// Emulation thread only.
static SDL_Rect seamless_canvas_changed = {0,0,0,0};
#endif
#ifdef SDL_PLATFORM_MACOS
// SheepRazor: on macOS the frame reaches the GPU through two textures made
// from pixel buffers, written in turn, in place of sdl_texture. The memory
// SDL_LockTexture hands out is new at every lock, and writing it faults on
// every page; a pixel buffer stays mapped. The GPU may still be reading the
// one presented last while the other is written. The one written has missed
// what the last present wrote into the other, so it gets that rectangle too.
// Made by kept_textures_create(); where they can't be, sdl_texture is used.
static void *kept_buffer[2];						// CVPixelBufferRef
static SDL_Texture *kept_texture[2];
static bool kept_whole[2];							// Not written yet: write all of it
static int kept_next;								// The one to write next
static SDL_Rect kept_last;							// What the last present wrote
static bool kept_check;								// SS_FRAME_TEXTURE=check
// In window mode with Metal, where the frame's memory can back a texture,
// neither is used: the frame is drawn from where the guest draws it, with
// no copy (frame_direct_create_osx()). SS_FRAME_TEXTURE=buffers goes back
// to the pixel buffers.
static void *direct_frame;							// From frame_direct_create_osx(), or NULL
static void *direct_pixels;							// The memory it is laid over
static bool direct_texture_old;						// sdl_texture has missed frames that were drawn from the frame's memory
static void *host_pages;							// host_surface's pixels where we allocate them (whole pages), or NULL
static size_t host_pages_size;
static bool direct_check;							// SS_FRAME_TEXTURE=directcheck
#endif
static int screen_depth;							// Depth of current screen
#ifdef SHEEPSHAVER
static SDL_Cursor *sdl_cursor = NULL;				// Copy of Mac cursor
#endif
static SDL_Palette *sdl_palette = NULL;				// Color palette to be used as CLUT and gamma table
static bool sdl_palette_changed = false;			// Flag: Palette changed, redraw thread must set new colors
static bool toggle_fullscreen = false;
static bool did_add_event_watch = false;

static bool mouse_grabbed = false;
static std::atomic<bool> mouse_let_go_by_hand(false);	// With the hotkey: the automatic grab holds off

// Mutex to protect SDL events
static SDL_Mutex *sdl_events_lock = NULL;
#define LOCK_EVENTS SDL_LockMutex(sdl_events_lock)
#define UNLOCK_EVENTS SDL_UnlockMutex(sdl_events_lock)

// Mutex to protect palette
static SDL_Mutex *sdl_palette_lock = NULL;
#define LOCK_PALETTE SDL_LockMutex(sdl_palette_lock)
#define UNLOCK_PALETTE SDL_UnlockMutex(sdl_palette_lock)

// Mutex to protect frame buffer
static SDL_Mutex *frame_buffer_lock = NULL;
#define LOCK_FRAME_BUFFER SDL_LockMutex(frame_buffer_lock)
#define UNLOCK_FRAME_BUFFER SDL_UnlockMutex(frame_buffer_lock)

// Previously set gamma tables
static uint16 last_gamma_red[256];
static uint16 last_gamma_green[256];
static uint16 last_gamma_blue[256];

// Video refresh function
static void VideoRefreshInit(void);
static void (*video_refresh)(void);


// Prototypes
static int redraw_func(void *arg);
#ifdef ENABLE_SEAMLESS
// The guest's own menu bar has been up since it last started: then
// seamless::ResetCount() + 1, else something else. Set at present time,
// read by desktop mode's switch for full-screen programs, once a tick.
static std::atomic<uint32> seamless_mbar_up(0);
// Desktop mode's Space has been reached and not yet left (read by the
// event loop, set once a tick)
static std::atomic<bool> seamless_space_reached(false);

// The rows of the overlay above a guest screen gh rows tall, as the overlay
// shows it now: all of seamless_top at the overlay's own size, as many as
// there is room for in desktop mode's full-screen Space (none below a
// camera housing, see seamless::SpaceLayout()), none in program mode, where
// the overlay shows the guest screen alone. What present_sdl_video() draws,
// the overlay's shape and the pointer all go by this.
static int seamless_rows(int gh)
{
	if (!sdl_window || seamless_program)
		return 0;
	int ww = 0, wh = 0;
	SDL_GetWindowSize(sdl_window, &ww, &wh);
	return seamless::BandRows(wh, gh, seamless_top);
}

// Until the guest has drawn its menu bar, an empty one is shown in its
// place: the host menu bar is already hidden by then, and the rows above
// the guest's are already black. Drawn in the grays of the platinum
// appearance, corners rounded into black as the guest's are.
static void seamless_draw_blank_menubar(int w, int h, int rows)
{
	// The guest's own menu bar is there when, near its left end, one colour
	// runs down it and a black line closes it. (Before that the guest shows
	// black, then the gray pattern of its startup screen.) Once seen it is
	// taken to stay, until the screen is black again.
	static bool seen = false;
	// The empty one is shown only until the guest first draws its own after
	// it starts. Once it has, rows black there are a program's, such as a
	// full-screen game's, and the guest draws its menu bar again itself when
	// the program is done; until then none is drawn in its place, as the
	// game's black screen used to bring this one back over the game. The
	// guest's menu bar counts as drawn when it is seen while its height,
	// MBarHeight, is set: through a restart the menu bar of before can stay
	// on the screen, and the height is 0 or -1 until the guest's own is up.
	// The height alone is no test of a menu bar hidden: a game hiding it sets
	// it to 0, but the Quake III demo, quitting, set it back to 20 for 46 ms
	// before it was 0 again, with the screen still black.
	static bool drawn = false;
	static uint32 resets = 0;
	if (resets != seamless::ResetCount()) {
		resets = seamless::ResetCount();
		drawn = false;
	}
	const int mbar = (int16)ReadMacInt16(0x0baa);
	if (host_surface && host_surface->pixels && SDL_BYTESPERPIXEL(host_surface->format) == 4 && w >= 32 && h > SEAMLESS_GUEST_MBAR) {
		const int x = 3;
		#define MBAR_PIXEL(y) (*(const uint32 *)((const uint8 *)host_surface->pixels + (size_t)(y) * host_surface->pitch + x * 4) & 0xffffff)
		const uint32 body = MBAR_PIXEL(9);
		bool same = true;
		for (int y = 10; y <= 17; y++)
			same = same && MBAR_PIXEL(y) == body;
		const bool was = seen;
		if (same && body != 0 && MBAR_PIXEL(19) == 0)
			seen = true;
		else if (same && body == 0 && MBAR_PIXEL(1) == 0)
			seen = false;
		if (seen != was)
			seamless::DebugLog(seen ? "the guest has drawn its menu bar" : "guest screen black where its menu bar goes");
		#undef MBAR_PIXEL
	}
	if (seen && mbar > 0 && !drawn) {
		drawn = true;
		seamless_mbar_up = seamless::ResetCount() + 1;
		seamless::DebugLog("the guest's menu bar is up since it started (height %d)", mbar);
	}
	static int last_mbar = 0x10000;		// No height read yet: out of int16's range
	if (mbar != last_mbar) {
		seamless::DebugLog("guest menu bar height %d", mbar);
		last_mbar = mbar;
	}
	// Shown until the guest's own is up since it started, a bar seen through a
	// restart included: else the rows show the guest's desktop pattern, below
	// the black band, while it starts again
	static int shown = -1;
	const bool show = seamless::BlankMenuBar(drawn, seen, mbar) && w >= 32;
	if ((int)show != shown) {
		seamless::DebugLog(show ? "an empty menu bar is shown until the guest draws its own"
			: !seen && drawn ? "no empty menu bar: the guest drew its own since it started" : "no empty menu bar");
		shown = show;
	}
	if (!show)
		return;

	// (Logical coordinates: the guest screen with 'rows' rows above it, none
	// in program mode, see seamless_rows())
	const float top = (float)rows, fw = (float)w;
	struct Band { int y, rows; uint8 gray; };
	static const Band bands[] = { {0, 1, 0xff}, {1, 17, 0xdd}, {18, 1, 0x99}, {19, 1, 0x00} };
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
		const SDL_FRect r = { 0, top + bands[i].y, fw, (float)bands[i].rows };
		SDL_SetRenderDrawColor(sdl_renderer, bands[i].gray, bands[i].gray, bands[i].gray, 255);
		SDL_RenderFillRect(sdl_renderer, &r);
	}
	// The ends: rows 0 to 18, seven columns on the left and six on the right
	static const uint8 left[8][7] = {
		{0x00,0x00,0x00,0x00,0x00,0x55,0xaa}, {0x00,0x00,0x00,0x55,0xaa,0xff,0xff},
		{0x00,0x00,0x55,0xdd,0xff,0xdd,0xdd}, {0x00,0x55,0xdd,0xff,0xdd,0xdd,0xdd},
		{0x00,0xaa,0xff,0xdd,0xdd,0xdd,0xdd}, {0x55,0xff,0xdd,0xdd,0xdd,0xdd,0xdd},
		{0xaa,0xff,0xdd,0xdd,0xdd,0xdd,0xdd}, {0xdd,0xff,0xdd,0xdd,0xdd,0xdd,0xdd} };
	static const uint8 right[8][6] = {
		{0x55,0x22,0x00,0x00,0x00,0x00}, {0xbb,0x88,0x55,0x00,0x00,0x00},
		{0xdd,0xbb,0x88,0x55,0x00,0x00}, {0xdd,0xdd,0xbb,0x88,0x55,0x00},
		{0xdd,0xdd,0xdd,0xbb,0x88,0x22}, {0xdd,0xdd,0xdd,0xdd,0xaa,0x55},
		{0xdd,0xdd,0xdd,0xdd,0xbb,0x77}, {0xdd,0xdd,0xdd,0xdd,0xcc,0x88} };
	for (int y = 0; y < 19; y++) {
		for (int x = 0; x < 7; x++) {
			const uint8 g = y < 8 ? left[y][x] : y == 18 ? (x == 0 ? 0xdd : 0x99) : (x == 0 ? 0xff : 0xdd);
			SDL_SetRenderDrawColor(sdl_renderer, g, g, g, 255);
			SDL_RenderPoint(sdl_renderer, (float)x, top + y);
		}
		for (int x = 0; x < 6; x++) {
			const uint8 g = y < 8 ? right[y][x] : y == 18 ? 0x99 : (x == 5 ? 0x99 : 0xdd);
			SDL_SetRenderDrawColor(sdl_renderer, g, g, g, 255);
			SDL_RenderPoint(sdl_renderer, (float)(w - 6 + x), top + y);
		}
	}
}
#endif

static int present_sdl_video();
static bool SDLCALL on_sdl_event_generated(void *userdata, SDL_Event *event);
static bool is_fullscreen(SDL_Window *);

// From sys_unix.cpp
extern void SysMountFirstFloppy(void);


/*
 *  SDL surface locking glue
 */

#ifdef ENABLE_VOSF
#define SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE) do {				\
	if (sdl_window && SDL_GetWindowFlags(sdl_window) & (SDL_WINDOW_FULLSCREEN))	\
		the_host_buffer = (uint8 *)(SURFACE)->pixels;			\
} while (0)
#else
#define SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE)
#endif

#define SDL_VIDEO_LOCK_SURFACE(SURFACE) do {	\
	if (SDL_MUSTLOCK(SURFACE)) {				\
		SDL_LockSurface(SURFACE);				\
		SDL_VIDEO_LOCK_VOSF_SURFACE(SURFACE);	\
	}											\
} while (0)

#define SDL_VIDEO_UNLOCK_SURFACE(SURFACE) do {	\
	if (SDL_MUSTLOCK(SURFACE))					\
		SDL_UnlockSurface(SURFACE);				\
} while (0)


/*
 *  Framebuffer allocation routines
 */

static void *vm_acquire_framebuffer(uint32 size)
{
#if defined(HAVE_MACH_VM) || defined(HAVE_MMAP_VM) && defined(__aarch64__)
	return vm_acquire_reserved(size);
#else
	// always try to reallocate framebuffer at the same address
	static void *fb = VM_MAP_FAILED;
	if (fb != VM_MAP_FAILED) {
		if (vm_acquire_fixed(fb, size) < 0) {
#ifndef SHEEPSHAVER
			printf("FATAL: Could not reallocate framebuffer at previous address\n");
#endif
			fb = VM_MAP_FAILED;
		}
	}
	if (fb == VM_MAP_FAILED)
		fb = vm_acquire(size, VM_MAP_DEFAULT | VM_MAP_32BIT);
	return fb;
#endif
}

static inline void vm_release_framebuffer(void *fb, uint32 size)
{
#if !(defined(HAVE_MACH_VM) || defined(HAVE_MMAP_VM) && defined(__aarch64__))
	vm_release(fb, size);
#endif
}

static inline int get_customized_color_depth(int default_depth)
{
	int display_color_depth = PrefsFindInt32("displaycolordepth");

	D(bug("Get displaycolordepth %d\n", display_color_depth));

	if(0 == display_color_depth)
		return default_depth;
	else{
		switch (display_color_depth) {
		case 8:
			return VIDEO_DEPTH_8BIT;
		case 15: case 16:
			return VIDEO_DEPTH_16BIT;
		case 24: case 32:
			return VIDEO_DEPTH_32BIT;
		default:
			return default_depth;
		}
	}
}

/*
 *  Windows message handler
 */

#ifdef WIN32
#include <dbt.h>
static WNDPROC sdl_window_proc = NULL;				// Window proc used by SDL

extern void SysMediaArrived(void);
extern void SysMediaRemoved(void);
extern HWND GetMainWindowHandle(void);

static LRESULT CALLBACK windows_message_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg) {
	case WM_DEVICECHANGE:
		if (wParam == DBT_DEVICEREMOVECOMPLETE) {
			DEV_BROADCAST_HDR *p = (DEV_BROADCAST_HDR *)lParam;
			if (p->dbch_devicetype == DBT_DEVTYP_VOLUME)
				SysMediaRemoved();
		}
		else if (wParam == DBT_DEVICEARRIVAL) {
			DEV_BROADCAST_HDR *p = (DEV_BROADCAST_HDR *)lParam;
			if (p->dbch_devicetype == DBT_DEVTYP_VOLUME)
				SysMediaArrived();
		}
		return 0;

	default:
		if (sdl_window_proc)
			return CallWindowProc(sdl_window_proc, hwnd, msg, wParam, lParam);
	}

	return DefWindowProc(hwnd, msg, wParam, lParam);
}
#endif


/*
 *  SheepShaver glue
 */

#ifdef SHEEPSHAVER
// Color depth modes type
typedef int video_depth;

// 1, 2, 4 and 8 bit depths use a color palette
static inline bool IsDirectMode(VIDEO_MODE const & mode)
{
	return IsDirectMode(mode.viAppleMode);
}

// Abstract base class representing one (possibly virtual) monitor
// ("monitor" = rectangular display with a contiguous frame buffer)
class monitor_desc {
public:
	monitor_desc(const vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id) {}
	virtual ~monitor_desc() {}

	// Get current Mac frame buffer base address
	uint32 get_mac_frame_base(void) const {return screen_base;}

	// Set Mac frame buffer base address (called from switch_to_mode())
	void set_mac_frame_base(uint32 base) {screen_base = base;}

	// Get current video mode
	const VIDEO_MODE &get_current_mode(void) const {return VModes[cur_mode];}

	// Called by the video driver to switch the video mode on this display
	// (must call set_mac_frame_base())
	virtual void switch_to_current_mode(void) = 0;

	// Called by the video driver to set the color palette (in indexed modes)
	virtual void set_palette(uint8 *pal, int num) = 0;
	
	// Called by the video driver to set the gamma table
	virtual void set_gamma(uint8 *gamma, int num) = 0;
};

// Vector of pointers to available monitor descriptions, filled by VideoInit()
static vector<monitor_desc *> VideoMonitors;

// Find Apple mode matching best specified dimensions
static int find_apple_resolution(int xsize, int ysize)
{
	if (xsize == 640 && ysize == 480)
		return APPLE_640x480;
	if (xsize == 800 && ysize == 600)
		return APPLE_800x600;
	if (xsize == 1024 && ysize == 768)
		return APPLE_1024x768;
	if (xsize == 1152 && ysize == 768)
		return APPLE_1152x768;
	if (xsize == 1152 && ysize == 900)
		return APPLE_1152x900;
#ifdef ENABLE_SEAMLESS
	// The standard sizes seamless mode offers each need an ID of their own,
	// beside the display's (usually APPLE_CUSTOM). This one is Apple's
	// 1152x870 (timingApple_1152x870_75hz), under the ID that is otherwise
	// 1152x900. Elsewhere it stays APPLE_CUSTOM, as before, so that a mode
	// the guest has saved in window mode keeps its ID.
	if (xsize == 1152 && ysize == 870 && seamless_mode)
		return APPLE_1152x900;
#endif
	if (xsize == 1280 && ysize == 1024)
		return APPLE_1280x1024;
	if (xsize == 1600 && ysize == 1200)
		return APPLE_1600x1200;
	return APPLE_CUSTOM;
}

// Display error alert
static void ErrorAlert(int error)
{
	ErrorAlert(GetString(error));
}
#endif


/*
 *  monitor_desc subclass for SDL display
 */

class SDL_monitor_desc : public monitor_desc {
public:
	SDL_monitor_desc(const vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id) : monitor_desc(available_modes, default_depth, default_id) {}
	~SDL_monitor_desc() {}

	virtual void switch_to_current_mode(void);
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num);

	bool video_open(void);
	void video_close(void);
};


/*
 *  Utility functions
 */

#ifdef SHEEPSHAVER
// Find palette size for given color depth
static int palette_size(int mode)
{
	switch (mode) {
	case VIDEO_DEPTH_1BIT: return 2;
	case VIDEO_DEPTH_2BIT: return 4;
	case VIDEO_DEPTH_4BIT: return 16;
	case VIDEO_DEPTH_8BIT: return 256;
	case VIDEO_DEPTH_16BIT: return 32;
	case VIDEO_DEPTH_32BIT: return 256;
	default: return 0;
	}
}
#endif

// Map video_mode depth ID to numerical depth value
static int mac_depth_of_video_depth(int video_depth)
{
	int depth = -1;
	switch (video_depth) {
	case VIDEO_DEPTH_1BIT:
		depth = 1;
		break;
	case VIDEO_DEPTH_2BIT:
		depth = 2;
		break;
	case VIDEO_DEPTH_4BIT:
		depth = 4;
		break;
	case VIDEO_DEPTH_8BIT:
		depth = 8;
		break;
	case VIDEO_DEPTH_16BIT:
		depth = 16;
		break;
	case VIDEO_DEPTH_32BIT:
		depth = 32;
		break;
	default:
		abort();
	}
	return depth;
}

// Map video_mode depth ID to SDL screen depth
static int sdl_depth_of_video_depth(int video_depth)
{
	return (video_depth <= VIDEO_DEPTH_8BIT) ? 8 : mac_depth_of_video_depth(video_depth);
}

// Get screen dimensions
static void sdl_display_dimensions(int &width, int &height)
{
	SDL_Rect rect = { 0 };
	SDL_DisplayID displayID = SDL_GetPrimaryDisplay();
	if (displayID) SDL_GetDisplayBounds(displayID, &rect);
	width = rect.w;
	height = rect.h;
}

static inline int sdl_display_width(void)
{
	int width, height;
	sdl_display_dimensions(width, height);
	return width;
}

static inline int sdl_display_height(void)
{
	int width, height;
	sdl_display_dimensions(width, height);
	return height;
}

// Check whether specified mode is available
static bool has_mode(int type, int width, int height, int depth)
{
	// Filter out out-of-bounds resolutions
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		return true;		// The guest screen is the size of whatever display it is on
#endif
	if (width > sdl_display_width() || height > sdl_display_height())
		return false;

	// Whatever size it is, beyond what we've checked, we'll scale to/from as appropriate.
	return true;
}

// Add mode to list of supported modes
static void add_mode(int type, int width, int height, int resolution_id, int bytes_per_row, int depth)
{
	// Filter out unsupported modes
	if (!has_mode(type, width, height, depth))
		return;

	// Fill in VideoMode entry
	VIDEO_MODE mode;
#ifdef SHEEPSHAVER
	resolution_id = find_apple_resolution(width, height);
	mode.viType = type;
#endif
	VIDEO_MODE_X = width;
	VIDEO_MODE_Y = height;
	VIDEO_MODE_RESOLUTION = resolution_id;
	VIDEO_MODE_ROW_BYTES = bytes_per_row;
	VIDEO_MODE_DEPTH = (video_depth)depth;
	VideoModes.push_back(mode);
}

#ifdef ENABLE_SEAMLESS
// Are the standard sizes offered (below)? macOS only for now: program mode
// has not been tried on Windows.
static bool seamless_modes_on(void)
{
#ifdef SDL_PLATFORM_WINDOWS
	return false;
#else
	return PrefsFindBool("seamlessmodes");
#endif
}
#endif

#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
// Seamless mode (prefs item "seamlessmodes"): besides the display's own
// size, the standard sizes that fit on it, for programs that switch to one
// (a game at 640x480, say). While the guest is at one of them its screen
// is shown scaled to fit the display, in desktop mode ("program mode", see
// seamless_program). At the depths the display's size has.
static void add_seamless_standard_modes(int type, int dw, int dh, int max_depth)
{
	if (!seamless_modes_on())
		return;
	int ws[8], hs[8];
	const int n = seamless::StandardModes(dw, dh, ws, hs, 8);
	for (int k = 0; k < n; k++) {
		const uint32 id = find_apple_resolution(ws[k], hs[k]);
		bool taken = false;
		for (size_t i = 0; i < VideoModes.size(); i++)
			taken |= VideoModes[i].viAppleID == id;
		if (taken) {		// An ID stands for one size only
			seamless::DebugLog("modes: %dx%d left out, its ID %02x is in use", ws[k], hs[k], (unsigned)id);
			continue;
		}
		for (int d = VIDEO_DEPTH_1BIT; d <= max_depth; d++)
			add_mode(type, ws[k], hs[k], id, TrivialBytesPerRow(ws[k], (video_depth)d), d);
	}
	char list[256];
	int len = 0;
	list[0] = 0;
	for (size_t i = 0; i < VideoModes.size() && len < (int)sizeof(list) - 24; i++)
		if (i == 0 || VideoModes[i].viAppleID != VideoModes[i - 1].viAppleID)
			len += snprintf(list + len, sizeof(list) - len, " %02x %dx%d", (unsigned)VideoModes[i].viAppleID,
				(int)VideoModes[i].viXsize, (int)VideoModes[i].viYsize);
	seamless::DebugLog("modes for a %dx%d display, to depth mode %02x:%s", dw, dh, max_depth, list);
}
#endif

#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
// Window sizes (prefs item "windowsizes"): in window mode, besides the
// window's own size and the smaller standard ones, the standard sizes that
// fit on the host display and the display's own size, for the guest to
// switch to. The window takes the size the guest switches to. Not on
// Windows, as for seamless mode.
static bool window_sizes_on(void)
{
#ifdef SDL_PLATFORM_WINDOWS
	return false;
#else
	return PrefsFindBool("windowsizes");
#endif
}

static bool window_sizes_offered = false;	// The standard sizes are in the list (window mode)
static std::vector<uint32> window_size_ids;	// Their IDs: held back from the Display Manager's start-up pick

static void add_window_standard_modes(int max_depth)
{
	if (!window_sizes_on())
		return;
	window_size_ids.clear();
	const int dw = sdl_display_width(), dh = sdl_display_height();
	int ws[9], hs[9];
	int n = seamless::StandardModes(dw, dh, ws, hs, 8);
	ws[n] = dw;				// The display's own size, last
	hs[n] = dh;
	n++;
	for (int k = 0; k < n; k++) {
		const bool own = ws[k] == dw && hs[k] == dh;
		bool listed = false;	// The size is already offered (the window's own size, at the display's size)
		for (size_t i = 0; i < VideoModes.size(); i++)
			listed |= VideoModes[i].viXsize == ws[k] && VideoModes[i].viYsize == hs[k];
		if (listed)
			continue;
		uint32 id = find_apple_resolution(ws[k], hs[k]);
		bool taken = false;
		for (size_t i = 0; i < VideoModes.size(); i++)
			taken |= VideoModes[i].viAppleID == id;
		if (id == APPLE_CUSTOM) {
			// 1152x870 has an ID of its own only in seamless mode: in
			// window mode it is not offered. The display's own size takes
			// the custom ID if no mode has it, else the second one
			if (!own)
				continue;
			if (taken) {
				id = APPLE_CUSTOM2;
				taken = false;
				for (size_t i = 0; i < VideoModes.size(); i++)
					taken |= VideoModes[i].viAppleID == id;
			}
		}
		if (taken)			// An ID stands for one size only
			continue;
		const size_t before = VideoModes.size();
		for (int d = VIDEO_DEPTH_1BIT; d <= max_depth; d++)
			add_mode(DISPLAY_WINDOW, ws[k], hs[k], id, TrivialBytesPerRow(ws[k], (video_depth)d), d);
		// add_mode() takes the ID from the size: the second custom ID is set here
		for (size_t i = before; i < VideoModes.size(); i++)
			VideoModes[i].viAppleID = id;
		window_size_ids.push_back(id);
	}
	window_sizes_offered = true;
}
#endif

// Set Mac frame layout and base address (uses the_buffer/MacFrameBaseMac)
static void set_mac_frame_buffer(SDL_monitor_desc &monitor, int depth, bool native_byte_order)
{
#if !REAL_ADDRESSING && !DIRECT_ADDRESSING
	int layout = FLAYOUT_DIRECT;
	if (depth == VIDEO_DEPTH_16BIT)
		layout = (screen_depth == 15) ? FLAYOUT_HOST_555 : FLAYOUT_HOST_565;
	else if (depth == VIDEO_DEPTH_32BIT)
		layout = (screen_depth == 24) ? FLAYOUT_HOST_888 : FLAYOUT_DIRECT;
	if (native_byte_order)
		MacFrameLayout = layout;
	else
		MacFrameLayout = FLAYOUT_DIRECT;
	monitor.set_mac_frame_base(MacFrameBaseMac);

	// Set variables used by UAE memory banking
	const VIDEO_MODE &mode = monitor.get_current_mode();
	MacFrameBaseHost = the_buffer;
	MacFrameSize = VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y;
	InitFrameBufferMapping();
#else
	monitor.set_mac_frame_base(Host2MacAddr(the_buffer));
#endif
	D(bug("monitor.mac_frame_base = %08x\n", monitor.get_mac_frame_base()));
}

// Set window name and class
static void set_window_name() {
	if (!sdl_window) return;
	const char *title = PrefsFindString("title");
	std::string s = title ? title : GetString(STR_WINDOW_TITLE);
    if (mouse_grabbed)
    {
        s += GetString(STR_WINDOW_TITLE_GRABBED_PRE);
		int hotkey = PrefsFindInt32("hotkey");
		hotkey = hotkey ? hotkey : 1;
		if (hotkey & 1) s += GetString(STR_WINDOW_TITLE_GRABBED1);
        if (hotkey & 2) s += GetString(STR_WINDOW_TITLE_GRABBED2);
        if (hotkey & 4) s += GetString(STR_WINDOW_TITLE_GRABBED4);
        s += GetString(STR_WINDOW_TITLE_GRABBED_POST);
	}
	SDL_SetWindowTitle(sdl_window, s.c_str());
}

// Migrate preferences items (XXX to be handled in MigratePrefs())
static void migrate_screen_prefs(void)
{
#ifdef SHEEPSHAVER
	// Look-up priorities are: "screen", "screenmodes", "windowmodes".
	if (PrefsFindString("screen"))
		return;

	uint32 window_modes = PrefsFindInt32("windowmodes");
	uint32 screen_modes = PrefsFindInt32("screenmodes");
	int width = 0, height = 0;
	if (screen_modes) {
		static const struct {
			int id;
			int width;
			int height;
		}
		modes[] = {
			{  1,	 640,	 480 },
			{  2,	 800,	 600 },
			{  4,	1024,	 768 },
			{ 64,	1152,	 768 },
			{  8,	1152,	 900 },
			{ 16,	1280,	1024 },
			{ 32,	1600,	1200 },
			{ 0, }
		};
		for (int i = 0; modes[i].id != 0; i++) {
			if (screen_modes & modes[i].id) {
				if (width < modes[i].width && height < modes[i].height) {
					width = modes[i].width;
					height = modes[i].height;
				}
			}
		}
	} else {
		if (window_modes & 1)
			width = 640, height = 480;
		if (window_modes & 2)
			width = 800, height = 600;
	}
	if (width && height) {
		char str[32];
		sprintf(str, "%s/%d/%d", screen_modes ? "dga" : "win", width, height);
		PrefsReplaceString("screen", str);
	}
#endif
}


/*
 *  Display "driver" classes
 */

class driver_base {
public:
	driver_base(SDL_monitor_desc &m);
	~driver_base();

	void init(); // One-time init
	void set_video_mode(int flags, int pitch);
	void adapt_to_video_mode();

	void update_palette(void);
	void suspend(void) {}
	void resume(void) {}
	void toggle_mouse_grab(void);
	void mouse_moved(int x, int y) { ADBMouseMoved(x, y); }

	void disable_mouse_accel(void);
	void restore_mouse_accel(void);

	void grab_mouse(void);
	void ungrab_mouse(void);

public:
	SDL_monitor_desc &monitor; // Associated video monitor
	const VIDEO_MODE mode;							// A copy: the mode table can change under a running driver

	bool init_ok;	// Initialization succeeded (we can't use exceptions because of -fomit-frame-pointer)
	SDL_Surface *s;	// The surface we draw into
};

#ifdef ENABLE_VOSF
static void update_display_window_vosf(driver_base *drv);
#endif
static void update_display_static(driver_base *drv);

static driver_base *drv = NULL;	// Pointer to currently used driver object

#ifdef ENABLE_VOSF
# include "video_vosf.h"
#endif

driver_base::driver_base(SDL_monitor_desc &m)
	: monitor(m), mode(m.get_current_mode()), init_ok(false), s(NULL)
{
	the_buffer = NULL;
	the_buffer_copy = NULL;
}

#ifdef SDL_PLATFORM_MACOS
static void kept_textures_destroy(void)
{
	for (int i = 0; i < 2; i++) {
		if (kept_texture[i])
			SDL_DestroyTexture(kept_texture[i]);
		kept_texture[i] = NULL;
		if (kept_buffer[i])
			frame_buffer_release_osx(kept_buffer[i]);
		kept_buffer[i] = NULL;
	}
	frame_direct_release_osx(direct_frame);
	direct_frame = NULL;
}

// The texture over the frame's own memory, if this mode can have one; why
// not otherwise
static bool direct_frame_create(int width, int height, std::string &why)
{
	if (!host_surface || host_surface->w != width || host_surface->h != height || host_surface->pitch < width * 4)
		why = "no frame of 32-bit pixels";
#ifdef ENABLE_SEAMLESS
	else if (seamless_mode)
		why = "seamless mode's mask";
#endif
#ifdef VIDEO_CHROMAKEY
	else if (display_type == DISPLAY_CHROMAKEY)
		why = "the chroma key";
#endif
	else if (host_surface == guest_surface ? host_surface->pixels != the_buffer :
		host_surface->pixels != host_pages || host_surface->format != SDL_PIXELFORMAT_ARGB8888)
		why = "the frame's memory is not ours";
	else {
		// Millions: the guest's own frame, in its byte order. Other depths:
		// the 32-bit surface the frame is converted into, in the host's
		char reason[200] = "";
		direct_frame = frame_direct_create_osx(SDL_GetRenderMetalLayer(sdl_renderer), host_surface->pixels,
			(size_t)host_surface->pitch * height, width, height, host_surface->pitch, host_surface == guest_surface,
			PrefsFindBool("scale_nearest"), reason, sizeof(reason));
		direct_pixels = direct_frame ? host_surface->pixels : NULL;
		direct_texture_old = true;
		why = reason;
	}
	return direct_frame != NULL;
}

// Make the two textures, or none, and say which way frames are uploaded
static void kept_textures_create(int width, int height)
{
	std::string why;
	const char *e = getenv("SS_FRAME_TEXTURE");
	kept_check = e && strcmp(e, "check") == 0;
	direct_check = e && strcmp(e, "directcheck") == 0;
	if (e && strcmp(e, "lock") == 0)
		why = "SS_FRAME_TEXTURE=lock";
	else if (strcmp(SDL_GetRendererName(sdl_renderer), "metal") != 0)
		why = "not the Metal renderer";
	else if (!e || !*e || direct_check) {
		std::string no;
		if (direct_frame_create(width, height, no)) {
			kept_next = 0;
			kept_last = SDL_Rect{0, 0, 0, 0};
			printf("Frame upload: none, the frame's own memory is the texture%s\n", direct_check ? ", checked" : "");
			return;
		}
		printf("Frame upload: no texture over the frame's own memory (%s)\n", no.c_str());
	}
	for (int i = 0; i < 2 && why.empty(); i++) {
		kept_buffer[i] = frame_buffer_create_osx(width, height);
		if (!kept_buffer[i]) {
			why = "no pixel buffer";
			break;
		}
		SDL_PropertiesID p = SDL_CreateProperties();
		SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ARGB8888);
		SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
		SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
		SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
		SDL_SetPointerProperty(p, SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER, kept_buffer[i]);
		kept_texture[i] = SDL_CreateTextureWithProperties(sdl_renderer, p);
		SDL_DestroyProperties(p);
		if (!kept_texture[i]) {
			why = std::string("no texture from a pixel buffer: ") + SDL_GetError();
			break;
		}
		SDL_SetTextureBlendMode(kept_texture[i], SDL_BLENDMODE_NONE);
		if (PrefsFindBool("scale_nearest"))
			SDL_SetTextureScaleMode(kept_texture[i], SDL_SCALEMODE_NEAREST);
		kept_whole[i] = true;
	}
	if (!why.empty())
		kept_textures_destroy();
	kept_next = 0;
	kept_last = SDL_Rect{0, 0, 0, 0};
	printf("Frame upload: %s%s%s\n", why.empty() ? (kept_check ? "pixel buffers, checked" : "pixel buffers") :
		"SDL_LockTexture (", why.c_str(), why.empty() ? "" : ")");
}
#endif

static void delete_sdl_video_surfaces()
{
#ifdef SDL_PLATFORM_MACOS
	kept_textures_destroy();
#endif
	if (sdl_texture) {
		SDL_DestroyTexture(sdl_texture);
		sdl_texture = NULL;
	}

	if (host_surface) {
		if (host_surface == guest_surface) {
			guest_surface = NULL;
		}
		
		SDL_DestroySurface(host_surface);
		host_surface = NULL;
	}
#ifdef SDL_PLATFORM_MACOS
	if (host_pages)
		munmap(host_pages, host_pages_size);
	host_pages = NULL;
#endif
	
	if (guest_surface) {
		SDL_DestroySurface(guest_surface);
		guest_surface = NULL;
	}
}

static void delete_sdl_video_window()
{
	if (sdl_renderer) {
		SDL_DestroyRenderer(sdl_renderer);
		sdl_renderer = NULL;
	}
	
	if (sdl_window) {
		SDL_DestroyWindow(sdl_window);
		sdl_window = NULL;
	}
}

static void shutdown_sdl_video()
{
	delete_sdl_video_surfaces();
	delete_sdl_video_window();
}

static float get_mag_rate()
{
	const char *s = PrefsFindString("mag_rate");
	float m;
	if (s == NULL || sscanf(s, "%f", &m) != 1) return 1;
	return m < 1 ? 1 : m > 4 ? 4 : m;
}

// SDL could not make the window, renderer or texture: VideoInit() fails and
// the emulator quits. Say which and why on standard error. On macOS, when
// the GUI is in use (no "nogui", as main_unix.cpp decides), say it in a
// message box too: an app opened from the Finder has no visible standard
// error. With "nogui" there is no box, as a run from a script would wait at
// it until someone closed it.
static void video_setup_failed(const char *what)
{
	char msg[512];
	snprintf(msg, sizeof(msg), "Cannot create the SDL %s: %s.%s", what, SDL_GetError(),
		strcmp(what, "renderer") == 0
			? " The sdlrender pref picks another render driver, such as \"sdlrender software\"."
			: "");
	fprintf(stderr, "ERROR: %s\n", msg);
#ifdef SDL_PLATFORM_MACOS
	if (!PrefsFindBool("nogui"))
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "SheepRazor cannot open its window", msg, NULL);
#endif
}

// SheepRazor: 256 colours and Thousands on their way to the 32-bit surface
// the texture is filled from. convert_rect() does what SDL_BlitSurface did
// here, with frame_convert.h's rows, which give the same pixels (tests/frame)
// in a fifth of the time for Thousands and about half for 256 colours.
// SS_FRAME_CONVERT=sdl keeps SDL_BlitSurface; SS_FRAME_CONVERT=check runs both
// and reports on standard error, every 5 seconds, the pixels that differ.
// The colour table is read when the first rectangle after a change of
// palette is converted, which is when SDL_BlitSurface builds its own.
static uint32 convert_lut[256];					// Host word of each index
static bool convert_lut_valid = false;			// The surface has been given a palette
static bool convert_lut_stale = false;			// The palette has changed since convert_lut was filled

static int convert_mode(void)					// 0 SDL_BlitSurface; 1 frame_convert.h; 2 both, compared
{
	static int mode = -1;
	if (mode < 0) {
		const char *e = getenv("SS_FRAME_CONVERT");
		mode = e && strcmp(e, "sdl") == 0 ? 0 : e && strcmp(e, "check") == 0 ? 2 : 1;
	}
	return mode;
}

// Convert rectangle r of guest_surface into host_surface. False: not a
// case handled here, and nothing was written. Called with the palette lock
// held, on the thread that presents.
static bool convert_rect(const SDL_Rect &r)
{
	if (!convert_mode() || !guest_surface || !host_surface || host_surface->format != SDL_PIXELFORMAT_ARGB8888
	 || guest_surface->w != host_surface->w || guest_surface->h != host_surface->h)
		return false;
	SDL_Rect c;
	const SDL_Rect all = { 0, 0, guest_surface->w, guest_surface->h };
	if (!SDL_GetRectIntersection(&r, &all, &c))
		return true;							// Nothing of it is on the surface
	const uint8 *src = (const uint8 *)guest_surface->pixels + (size_t)c.y * guest_surface->pitch;
	uint32 *dst = (uint32 *)((uint8 *)host_surface->pixels + (size_t)c.y * host_surface->pitch) + c.x;
	if (guest_surface->format == SDL_PIXELFORMAT_INDEX8) {
		if (!convert_lut_valid || !sdl_palette)
			return false;
		if (convert_lut_stale) {
			convert_lut_stale = false;
			for (int i = 0; i < 256; i++) {
				const SDL_Color &k = sdl_palette->colors[i];
				convert_lut[i] = (uint32)k.a << 24 | k.r << 16 | k.g << 8 | k.b;
			}
		}
		for (int y = 0; y < c.h; y++) {
			frame_convert::index8_row(dst, src + c.x, convert_lut, c.w);
			src += guest_surface->pitch;
			dst += host_surface->pitch >> 2;
		}
	} else if (guest_surface->format == SDL_PIXELFORMAT_RGB565) {
		for (int y = 0; y < c.h; y++) {
			frame_convert::rgb565_row(dst, (const uint16 *)src + c.x, c.w);
			src += guest_surface->pitch;
			dst += host_surface->pitch >> 2;
		}
	} else
		return false;
	if (convert_mode() == 2) {
		// The same rectangle through SDL_BlitSurface. In Thousands the
		// redraw thread writes guest_surface meanwhile: pixels it changed
		// between the two conversions count as different here.
		static SDL_Surface *want = NULL;
		static uint64 rects, pixels, differ, last_report;
		if (want && (want->w != host_surface->w || want->h != host_surface->h)) {
			SDL_DestroySurface(want);
			want = NULL;
		}
		if (!want)
			want = SDL_CreateSurface(host_surface->w, host_surface->h, SDL_PIXELFORMAT_ARGB8888);
		SDL_Rect from = c, to = c;
		if (want && SDL_BlitSurface(guest_surface, &from, want, &to)) {
			rects++;
			pixels += (uint64)c.w * c.h;
			for (int y = c.y; y < c.y + c.h; y++) {
				const uint32 *a = (const uint32 *)((const uint8 *)host_surface->pixels + (size_t)y * host_surface->pitch) + c.x;
				const uint32 *b = (const uint32 *)((const uint8 *)want->pixels + (size_t)y * want->pitch) + c.x;
				if (memcmp(a, b, (size_t)c.w * 4) != 0)
					for (int x = 0; x < c.w; x++)
						differ += a[x] != b[x];
			}
		}
		const uint64 t = SDL_GetTicks();
		if (t - last_report >= 5000) {
			fprintf(stderr, "convert-check at %.0fs: %llu rectangles, %llu pixels, %llu differ from SDL_BlitSurface (%s)\n", t / 1e3,
				(unsigned long long)rects, (unsigned long long)pixels, (unsigned long long)differ,
				guest_surface->format == SDL_PIXELFORMAT_INDEX8 ? "256 colours or fewer" : "Thousands");
			rects = pixels = differ = 0;
			last_report = t;
		}
	}
	return true;
}

static SDL_Surface *init_sdl_video(int width, int height, int depth, Uint32 flags, int pitch)
{
    if (guest_surface) {
        delete_sdl_video_surfaces();
    }
    
#ifdef ENABLE_SEAMLESS
	// The guest has switched to the size of a changed display: from here
	// on that display's layout is the one in use
	if (seamless_mode && seamless_next_valid && width == seamless_next.w && height == seamless_next.h) {
		seamless_layout = seamless_next;
		seamless_next_valid = false;
		seamless_top = seamless_layout.top;
		seamless_fast_refresh = seamless_layout.fast;
		seamless_shape_reset = true;
		seamless::HostReplaceAll();
		seamless::DebugLog("layout in use: display at %d,%d, guest screen %dx%d, %d rows above it",
			seamless_layout.x, seamless_layout.y, seamless_layout.w, seamless_layout.h, seamless_layout.top);
	}
#endif
	int window_width = width;
	int window_height = height;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode) {
		// Program mode: any size but the display's (offered only with
		// prefs item "seamlessmodes", see add_seamless_standard_modes)
		const bool program = seamless_size_id && (width != seamless_layout.w || height != seamless_layout.h);
		if (program != seamless_program.load()) {
			seamless_program = program;
			seamless::program_mode = program;
			if (program)
				seamless::DebugLog("program mode: the guest is at %dx%d, shown scaled to fit the %dx%d display in desktop mode",
					width, height, seamless_layout.w, seamless_layout.h);
			else
				seamless::DebugLog("program mode over: the guest is back at the display's size, %dx%d", width, height);
		}
		if (program) {
			window_width = seamless_layout.w;	// The overlay stays the display's size
			window_height = seamless_layout.h;
		}
		window_height += seamless_top;	// Rows above the guest screen, filled in by present_sdl_video()
	}
#endif
	Uint32 window_flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
	const int window_flags_to_monitor = SDL_WINDOW_FULLSCREEN;
	
	if (flags & SDL_WINDOW_FULLSCREEN) {
		window_flags |= SDL_WINDOW_FULLSCREEN;
		window_width = sdl_display_width();
		window_height = sdl_display_height();
	}
	
	if (sdl_window) {
		int old_window_width, old_window_height, old_window_flags;
		SDL_GetWindowSize(sdl_window, &old_window_width, &old_window_height);
		old_window_flags = SDL_GetWindowFlags(sdl_window);
		float m = get_mag_rate();
#ifdef ENABLE_SEAMLESS
		if (seamless_mode && !(window_flags & SDL_WINDOW_FULLSCREEN)) {
			// The overlay is resized, not made anew: a new window would
			// show at once, whether or not the emulator is the active
			// application, and would have to be set up from scratch. In
			// desktop mode's full-screen Space (SDL's full-screen flag, or
			// space_mode where the window was put there directly) it is
			// left as it is, display-sized: it was made anew there, when
			// the flag was taken for a change, and a program entering or
			// leaving program mode switches there, as the guest does to
			// the Space's size. Back from the Space it is given its size
			// (seamless_tick).
			if ((old_window_width != m * window_width || old_window_height != m * window_height)
			 && !(old_window_flags & SDL_WINDOW_FULLSCREEN) && !seamless::space_mode) {
				SDL_SetWindowSize(sdl_window, (int)(m * window_width), (int)(m * window_height));
				SDL_SetWindowPosition(sdl_window, seamless_layout.x, seamless_layout.y);
				SDL_SyncWindow(sdl_window);
			}
		} else
#endif
		if (old_window_width != m * window_width ||
			old_window_height != m * window_height ||
			(old_window_flags & window_flags_to_monitor) != (window_flags & window_flags_to_monitor))
		{
			delete_sdl_video_window();
		}
	}
	
#ifdef SDL_PLATFORM_MACOS
	if (MetalIsAvailable()) window_flags |= SDL_WINDOW_METAL;
#endif
	
	if (!sdl_window) {
		float m = get_mag_rate();
#ifdef VIDEO_CHROMAKEY
		if (display_type == DISPLAY_CHROMAKEY) {
			window_flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT;
			SDL_SetHint("SDL_MOUSE_FOCUS_CLICKTHROUGH", "1");
		}
#endif
		SDL_WindowFlags create_flags = window_flags;
#ifdef ENABLE_SEAMLESS
		if (seamless_mode) {
			window_flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT;
			SDL_SetHint("SDL_MOUSE_FOCUS_CLICKTHROUGH", "1");
			create_flags = window_flags;
			// Test switches from the environment, before the overlay is made:
			// with nooverlay it is never shown at all
			seamless::DebugSwitchesFromEnv();
			if (seamless::debug_no_overlay)
				create_flags |= SDL_WINDOW_HIDDEN;
		}
#endif
		sdl_window = SDL_CreateWindow(
			"",
			m * window_width,
			m * window_height,
			create_flags);
		if (!sdl_window) {
			video_setup_failed("window");
			shutdown_sdl_video();
			return NULL;
		}
		SDL_SyncWindow(sdl_window); // needed for fullscreen
		set_window_name();
	}
	
	// Some SDL events (regarding some native-window events), need processing
	// as they are generated.  SDL2 has a facility, SDL_AddEventWatch(), which
	// allows events to be processed as they are generated.
	if (!did_add_event_watch) {
		SDL_AddEventWatch(&on_sdl_event_generated, NULL);
		did_add_event_watch = true;
	}

	if (!sdl_renderer) {
		const char *render_driver = PrefsFindString("sdlrender");
#if defined(WIN32) && defined(ENABLE_SEAMLESS)
		// Seamless mode's windows are transparent, and the software renderer
		// (the Windows default, from prefs_windows.cpp) leaves them white.
		// SDL then picks Direct3D.
		if (seamless_mode && render_driver && !strcmp(render_driver, "software"))
			render_driver = NULL;
#endif
		if (render_driver) {
			SDL_SetHint(SDL_HINT_RENDER_DRIVER, render_driver);
		}
		else {
#ifdef WIN32
#ifdef ENABLE_SEAMLESS
			if (!seamless_mode)
#endif
				SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
#elif defined(SDL_PLATFORM_MACOS)
			SDL_SetHint(SDL_HINT_RENDER_DRIVER, window_flags & SDL_WINDOW_METAL ? "metal" : "opengl");
#else
			SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
#endif
	    }

		bool sdl_vsync = PrefsFindBool("sdl_vsync");
		if (sdl_vsync) {
			SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
		}

		sdl_renderer = SDL_CreateRenderer(sdl_window, NULL);

		if (!sdl_renderer) {
			video_setup_failed("renderer");
			shutdown_sdl_video();
			return NULL;
		}
		sdl_renderer_thread_id = SDL_ThreadID();

		printf("Using SDL_Renderer driver: %s\n", SDL_GetRendererName(sdl_renderer));
	}
    
    if (!sdl_update_video_mutex) {
        sdl_update_video_mutex = SDL_CreateMutex();
    }

	SDL_assert(sdl_texture == NULL);
	sdl_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
    if (!sdl_texture) {
        video_setup_failed("texture");
        shutdown_sdl_video();
        return NULL;
    }
	SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_NONE);

    sdl_update_video_rect.x = 0;
    sdl_update_video_rect.y = 0;
    sdl_update_video_rect.w = 0;
    sdl_update_video_rect.h = 0;

	SDL_assert(guest_surface == NULL);
	SDL_assert(host_surface == NULL);
	convert_lut_valid = false;					// A new surface has no palette until update_palette()
    switch (depth) {
		case VIDEO_DEPTH_1BIT:
		case VIDEO_DEPTH_2BIT:
		case VIDEO_DEPTH_4BIT:
            guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0));
            break;
		case VIDEO_DEPTH_8BIT:
#ifdef ENABLE_VOSF
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0));
#else
			guest_surface = SDL_CreateSurfaceFrom(width, height, SDL_GetPixelFormatForMasks(8, 0, 0, 0, 0), the_buffer, pitch);
#endif
			break;
		case VIDEO_DEPTH_16BIT:
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(16, 0xf800, 0x07e0, 0x001f, 0));
			break;
		case VIDEO_DEPTH_32BIT:
#ifdef ENABLE_VOSF
			guest_surface = SDL_CreateSurface(width, height, SDL_GetPixelFormatForMasks(32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000));
#else
			guest_surface = SDL_CreateSurfaceFrom(width, height, SDL_GetPixelFormatForMasks(32, 0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff), the_buffer, pitch);
#endif
			host_surface = guest_surface;
			break;
        default:
            printf("WARNING: An unsupported depth of %d was used\n", depth);
            break;
    }
    if (!guest_surface) {
        shutdown_sdl_video();
        return NULL;
    }

    if (!host_surface) {
		SDL_PropertiesID props = SDL_GetTextureProperties(sdl_texture);
		SDL_PixelFormat texture_format = (SDL_PixelFormat)SDL_GetNumberProperty(props, SDL_PROP_TEXTURE_FORMAT_NUMBER, 0);
#ifdef SDL_PLATFORM_MACOS
		// In whole pages of our own, so that a texture can be laid over it
		// (direct_frame_create())
		if (texture_format == SDL_PIXELFORMAT_ARGB8888) {
			host_pages_size = ((size_t)width * 4 * height + 16383) & ~(size_t)16383;
			host_pages = mmap(NULL, host_pages_size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
			if (host_pages == MAP_FAILED)
				host_pages = NULL;
			else
				host_surface = SDL_CreateSurfaceFrom(width, height, texture_format, host_pages, width * 4);
		}
		if (!host_surface)
#endif
        host_surface = SDL_CreateSurface(width, height, texture_format);
        if (!host_surface) {
        	printf("ERROR: Unable to create host SDL_surface: %s\n", SDL_GetError());
            shutdown_sdl_video();
            return NULL;
        }
    }

	int logical_height = height;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && !seamless_program)
		logical_height += seamless_rows(height);	// (Kept up to date by seamless_present_rows())
	if (seamless_program) {
		// The guest screen alone, letterboxed in the display-sized overlay
		int ww = 0, wh = 0;
		SDL_GetWindowSize(sdl_window, &ww, &wh);
		const seamless::FitRect f = seamless::FitScreen(ww, wh, SDL_GetWindowPixelDensity(sdl_window), width, height,
			PrefsFindBool("scale_integer"));
		seamless::DebugLog("program mode: overlay %dx%d points, density %.2f; guest screen %dx%d shown at %.1f,%.1f %.1fx%.1f points",
			ww, wh, SDL_GetWindowPixelDensity(sdl_window), width, height, f.x, f.y, f.w, f.h);
	}
#endif
	if (!SDL_SetRenderLogicalPresentation(sdl_renderer, width, logical_height,
		PrefsFindBool("scale_integer") ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE : SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
		printf("ERROR: Unable to set SDL rendeer's logical size (to %dx%d): %s\n",
			   width, height, SDL_GetError());
		shutdown_sdl_video();
		return NULL;
	}
#ifdef ENABLE_SEAMLESS
	if (seamless_program) {
		SDL_FRect r = { 0, 0, 0, 0 };
		if (SDL_GetRenderLogicalPresentationRect(sdl_renderer, &r))
			seamless::DebugLog("program mode: SDL's letterbox at %.1f,%.1f %.1fx%.1f pixels", r.x, r.y, r.w, r.h);
	}
#endif
	if (PrefsFindBool("scale_nearest"))
		SDL_SetTextureScaleMode(sdl_texture, SDL_SCALEMODE_NEAREST);
#ifdef SDL_PLATFORM_MACOS
	kept_textures_create(width, height);
#endif

    return guest_surface;
}

// SheepRazor: the guest's gamma ramp. SDL 3 cannot set the host display's,
// and that would change every other program's picture too. The ramp is
// applied here to the guest's pixels on their way to the host instead: to
// the frame as it goes into texture memory (upload_rect_gamma), into the
// seamless host windows and the canvas, and to the host cursor's image.
// Thousands and Millions only: at 256 colours and below the video driver
// has put the colours through the ramp already (SetEntries).
//
// Mac OS sets a ramp of its own when it starts: the correction for the
// monitor it takes itself to have (9.0.4: 0, 98, 158, 209, 255 at 0, 64,
// 128, 192, 255, which makes a tube of gamma 2.5 show 1.8). The host's
// display has its own correction, and the frame has always been shown
// without the guest's. So the first ramp set that is not the identity and
// runs from 0 to 255 without falling is taken as the Mac's own (the base),
// and pixels go through what a later ramp changes from it: a pixel is
// shown as the value that gives, through the base, what it gives through
// the ramp now. A fade to black is black, half a fade is as dark as on the
// Mac, and a ramp chosen in Monitors shows until the emulator quits.
// While the ramp is the base, or the identity before there is a base,
// nothing is done and nothing costs anything. Prefs item "gamma" (on by
// default); false shows the frame as the guest wrote it, as before.
// Written and read on the emulation thread, which presents.
static uint8 gamma_lut[3][256];				// Red, green, blue
static bool gamma_lut_set = false;			// A ramp is set that changes pixels
static uint8 gamma_base[3][256];
static bool gamma_base_taken = false;

// Test channel ("gamma test R G B"): the ramp scaled to these percentages,
// taken up at the next VBL
static std::atomic<int> gamma_test[3] = { {100}, {100}, {100} };
static std::atomic<bool> gamma_test_new(false);

static inline bool gamma_lut_on(void)
{
	return gamma_lut_set && guest_surface && SDL_BITSPERPIXEL(guest_surface->format) > 8;
}

// upload_rect() through the ramp
static void upload_rect_gamma(const SDL_Rect &r, uint8 *dst, int dstPitch, const uint8 *mask, int mask_stride)
{
	const bool swap = host_surface == guest_surface;
	const uint8 *lr = gamma_lut[0], *lg = gamma_lut[1], *lb = gamma_lut[2];
	bool blank = false;
#ifdef ENABLE_SEAMLESS
	if (!seamless_mode)
		mask = NULL;
	else if (!mask)
		blank = true;						// No mask: nothing of the guest shows
#else
	mask = NULL;
#endif
	for (int y = 0; y < r.h; y++) {
		const uint32_t *SDL_RESTRICT s = (const uint32_t *)((const uint8 *)host_surface->pixels +
			(size_t)(r.y + y) * host_surface->pitch) + r.x;
		uint32_t *SDL_RESTRICT d = (uint32_t *)(dst + (size_t)y * dstPitch);
		if (blank) {
			memset(d, 0, (size_t)r.w * 4);
			continue;
		}
		const uint8 *m = mask ? mask + (size_t)(r.y + y) * mask_stride + r.x : NULL;
		for (int x = 0; x < r.w; x++) {
			const uint32_t v = swap ? __builtin_bswap32(s[x]) : s[x];
			const uint32_t g = 0xff000000 | ((uint32_t)lr[(v >> 16) & 0xff] << 16) | ((uint32_t)lg[(v >> 8) & 0xff] << 8) | lb[v & 0xff];
			d[x] = m ? g & (uint32_t)-(int32_t)(m[x] != 0) : g;
		}
	}
}

// Copy one rectangle of the frame into texture memory, dst being where its
// top left pixel goes. In seamless mode, pixels outside guest windows become
// fully transparent; mask is the seamless mask at this display's top left.
static void upload_rect(const SDL_Rect &r, uint8 *dst, int dstPitch, const uint8 *mask, int mask_stride)
{
	const uint32_t *srcPixels = (const uint32_t *)((const uint8_t *)host_surface->pixels +
		r.y * host_surface->pitch +
		r.x * SDL_GetPixelFormatDetails(host_surface->format)->bytes_per_pixel);
	uint32_t *dstPixels = (uint32_t *)dst;
#ifdef VIDEO_CHROMAKEY
	if (display_type != DISPLAY_CHROMAKEY)
#endif
	if (gamma_lut_on()) {
		upload_rect_gamma(r, dst, dstPitch, mask, mask_stride);
		return;
	}
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && mask) {
		// The copy and the mask in one pass with no branch in it, which
		// the compiler makes vector code of: 3.5 times as fast as a copy
		// followed by a pass with a test for each pixel
		const bool swap = host_surface == guest_surface;
		for (int y = 0; y < r.h; y++) {
			const uint32_t *SDL_RESTRICT s = srcPixels;
			uint32_t *SDL_RESTRICT d = dstPixels;
			const uint8 *SDL_RESTRICT m = mask + (size_t)(r.y + y) * mask_stride + r.x;
			if (swap)
				for (int x = 0; x < r.w; x++)
					d[x] = (__builtin_bswap32(s[x]) | 0xff000000) & (uint32_t)-(int32_t)(m[x] != 0);
			else
				for (int x = 0; x < r.w; x++)
					d[x] = (s[x] | 0xff000000) & (uint32_t)-(int32_t)(m[x] != 0);
			srcPixels += host_surface->pitch >> 2;
			dstPixels += dstPitch >> 2;
		}
		return;
	}
#endif
#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY && host_surface == guest_surface)
		for (int y = 0; y < r.h; y++) {
			for (int x = 0; x < r.w; x++) {
				uint32 d = srcPixels[x];
				dstPixels[x] = __builtin_bswap32(d | (d == VIDEO_CHROMAKEY ? 0 : 0xff)); // alpha value
			}
			srcPixels += host_surface->pitch >> 2;
			dstPixels += dstPitch >> 2;
		}
	else
#endif
		if (host_surface == guest_surface)
			for (int y = 0; y < r.h; y++) {
				frame_convert::swap32_row(dstPixels, srcPixels, r.w);	// Vector code, which the loop written here was not
				srcPixels += host_surface->pitch >> 2;
				dstPixels += dstPitch >> 2;
			}
		else
			for (int y = 0; y < r.h; y++) {
				memcpy(dstPixels, srcPixels, r.w << 2);
				srcPixels += host_surface->pitch >> 2;
				dstPixels += dstPitch >> 2;
			}
#ifdef ENABLE_SEAMLESS
	if (seamless_mode) {					// No mask: nothing of the guest shows
		uint32_t *row = (uint32_t *)dst;
		for (int y = 0; y < r.h; y++) {
			memset(row, 0, (size_t)r.w * 4);
			row += dstPitch >> 2;
		}
	}
#endif
}

#ifdef SDL_PLATFORM_MACOS
// Whether a holds all of b
static bool rect_holds(const SDL_Rect &a, const SDL_Rect &b)
{
	return b.x >= a.x && b.y >= a.y && b.x + b.w <= a.x + a.w && b.y + b.h <= a.y + a.h;
}

// SS_FRAME_TEXTURE=check: convert the whole frame again and compare the
// pixel buffer just written with it. A pixel that differs is stale: the
// frame changed after the compare that found this present's rectangle, as
// with SDL_LockTexture. A pixel is wrong if it also differs from what
// SDL_LockTexture would show, which is kept here in 'old' (restart: the
// first present after the buffers were made, which writes the whole frame).
// Not counted when OpenGL or RAVE wrote into the frame meanwhile (seq0 =
// frame_write_seq before the upload): the frame changed under the upload.
static void kept_check_frame(const uint8 *base, int pitch, const uint8 *mask, int mask_stride, uint32 seq0,
	const SDL_Rect &rect, bool restart)
{
	static std::vector<uint8> want, old;
	static uint64 presents, stale, stale_px, wrong, wrong_px, skipped, last_report;
	const int w = host_surface->w, h = host_surface->h;
	want.resize((size_t)pitch * h);
	const SDL_Rect all = { 0, 0, w, h };
	upload_rect(all, want.data(), pitch, mask, mask_stride);
	if (restart || old.size() != want.size()) {
		old = want;
		fprintf(stderr, "frame-check: pixel buffers %dx%d, %d bytes a row\n", w, h, pitch);
	} else
		for (int y = rect.y; y < rect.y + rect.h; y++)
			memcpy(&old[(size_t)y * pitch + rect.x * 4], &want[(size_t)y * pitch + rect.x * 4], (size_t)rect.w * 4);
	uint64 n = 0, m = 0;
	for (int y = 0; y < h; y++) {
		const uint32_t *a = (const uint32_t *)(base + (size_t)y * pitch);
		const uint32_t *b = (const uint32_t *)(want.data() + (size_t)y * pitch);
		const uint32_t *o = (const uint32_t *)(old.data() + (size_t)y * pitch);
		if (memcmp(a, b, (size_t)w * 4) != 0)
			for (int x = 0; x < w; x++)
				if (a[x] != b[x]) {
					n++;
					m += a[x] != o[x];
				}
	}
	if ((seq0 & 1) || frame_write_seq.load() != seq0)
		skipped++;
	else {
		presents++;
		stale += n != 0;
		stale_px += n;
		wrong += m != 0;
		wrong_px += m;
	}
	const uint64 t = SDL_GetTicks();
	if (t - last_report >= 5000) {
		fprintf(stderr, "frame-check at %.0fs: %llu presents; stale: %llu, %llu pixels; wrong: %llu, %llu pixels; "
			"%llu not counted (a picture written meanwhile)\n", t / 1e3, (unsigned long long)presents,
			(unsigned long long)stale, (unsigned long long)stale_px, (unsigned long long)wrong,
			(unsigned long long)wrong_px, (unsigned long long)skipped);
		presents = stale = stale_px = wrong = wrong_px = skipped = 0;
		last_report = t;
	}
}

// SS_FRAME_TEXTURE=check, window mode: every 5 seconds, read back what the
// renderer drew from the pixel buffer and compare it with the frame. Only
// where the window shows the frame one to one
static void kept_check_readback(void)
{
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		return;
#endif
	static uint64 last;
	static std::vector<uint32_t> want;
	const uint64 t = SDL_GetTicks();
	if (t - last < 5000)
		return;
	last = t;
	const uint32 seq0 = frame_write_seq.load();
	SDL_Surface *got = SDL_RenderReadPixels(sdl_renderer, NULL);
	SDL_Surface *g = got && got->format != SDL_PIXELFORMAT_ARGB8888 ? SDL_ConvertSurface(got, SDL_PIXELFORMAT_ARGB8888) : got;
	const int w = host_surface->w, h = host_surface->h;
	if (!g)
		fprintf(stderr, "frame-readback at %.0fs: no read-back: %s\n", t / 1e3, SDL_GetError());
	else if (g->w != w || g->h != h)
		fprintf(stderr, "frame-readback at %.0fs: not compared: drawn %dx%d, frame %dx%d\n", t / 1e3, g->w, g->h, w, h);
	else {
		want.resize((size_t)w * h);
		const SDL_Rect all = { 0, 0, w, h };
		upload_rect(all, (uint8 *)want.data(), w * 4, NULL, 0);
		uint64 n = 0;
		for (int y = 0; y < h; y++) {
			const uint32_t *a = (const uint32_t *)((const uint8 *)g->pixels + (size_t)y * g->pitch);
			const uint32_t *b = want.data() + (size_t)y * w;
			for (int x = 0; x < w; x++)
				n += ((a[x] ^ b[x]) & 0xffffff) != 0;
		}
		const bool torn = (seq0 & 1) || frame_write_seq.load() != seq0;
		// What was drawn: the mean and the greatest of each channel
		uint64 sum[3] = { 0, 0, 0 };
		uint32_t top[3] = { 0, 0, 0 };
		for (int y = 0; y < h; y++) {
			const uint32_t *a = (const uint32_t *)((const uint8 *)g->pixels + (size_t)y * g->pitch);
			for (int x = 0; x < w; x++)
				for (int c = 0; c < 3; c++) {
					const uint32_t v = (a[x] >> (16 - 8 * c)) & 0xff;
					sum[c] += v;
					if (v > top[c]) top[c] = v;
				}
		}
		const double px = (double)w * h;
		fprintf(stderr, "frame-readback at %.0fs: %dx%d, %llu pixels differ%s; drawn: mean %.1f %.1f %.1f, greatest %u %u %u%s\n",
			t / 1e3, w, h, (unsigned long long)n, torn ? " (a picture was written meanwhile)" : "",
			sum[0] / px, sum[1] / px, sum[2] / px, top[0], top[1], top[2], gamma_lut_on() ? " (through the gamma ramp)" : "");
	}
	if (g && g != got)
		SDL_DestroySurface(g);
	if (got)
		SDL_DestroySurface(got);
}
#endif

#ifdef ENABLE_SEAMLESS
// Before a present in seamless mode: the rows above the guest screen as the
// overlay is now (seamless_rows()), and SDL's logical presentation set to
// match, the guest screen and those rows scaled to fit the window. The
// window changes size on its way into desktop mode's Space and out of it.
// Each change is logged with where the guest screen is shown.
static int seamless_present_rows(void)
{
	const int gw = host_surface->w, gh = host_surface->h;
	const int rows = seamless_rows(gh);
	int lw = 0, lh = 0;
	SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_LETTERBOX;
	SDL_GetRenderLogicalPresentation(sdl_renderer, &lw, &lh, &mode);
	if (mode == SDL_LOGICAL_PRESENTATION_DISABLED)
		mode = PrefsFindBool("scale_integer") ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE : SDL_LOGICAL_PRESENTATION_LETTERBOX;
	if (lw != gw || lh != gh + rows)
		SDL_SetRenderLogicalPresentation(sdl_renderer, gw, gh + rows, mode);
	static int last[5] = { -1, -1, -1, -1, -1 };
	int ww = 0, wh = 0;
	SDL_GetWindowSize(sdl_window, &ww, &wh);
	const int now[5] = { ww, wh, gw, gh, rows };
	if (memcmp(now, last, sizeof(now)) != 0) {
		memcpy(last, now, sizeof(now));
		const seamless::FitRect f = seamless::FitScreen(ww, wh, SDL_GetWindowPixelDensity(sdl_window), gw, gh + rows,
			mode == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
		seamless::DebugLog("overlay %dx%d points: guest screen %dx%d with %d rows above it, shown at %.2f,%.2f %.2fx%.2f, scale %.3f",
			ww, wh, gw, gh, rows, f.x, f.y, f.w, f.h, gw > 0 ? f.w / gw : 0.0f);
	}
	return rows;
}
#endif

static int present_sdl_video()
{
#ifdef ENABLE_SEAMLESS
	if (SDL_RectEmpty(&sdl_update_video_rect)) {
		if (!seamless_present_only)
			seamless_host_frame(false);		// Windows can still have moved
		return 0;
	}
#endif
	if (SDL_RectEmpty(&sdl_update_video_rect)) return 0;
	
	if (!sdl_renderer || !sdl_texture || !guest_surface) {
		printf("WARNING: A video mode does not appear to have been set.\n");
		return -1;
	}

	// Some systems, such as D3D9, can fail if and when they are used across
	// certain operations.  To address this, only utilize SDL_Renderer in a
	// single thread, preferably the main thread.
	//
	// This was added as part of a fix for https://github.com/DavidLudwig/macemu/issues/21
	// "BasiliskII, Win32: resizing a window does not stretch "
	SDL_assert(SDL_ThreadID() == sdl_renderer_thread_id);
	frame_stats::Timer stats_present(frame_stats::PRESENT);
	uint64 stats_t = frame_stats::now();
#ifdef ENABLE_SEAMLESS
	const int seamless_shown_rows = seamless_mode && host_surface ? seamless_present_rows() : 0;
#endif

	// Make sure the display's internal (to SDL, possibly the OS) buffer gets
	// cleared.  Not doing so can, if and when letterboxing is applied (whereby
	// colored bars are drawn on the screen's sides to help with aspect-ratio
	// correction), the colored bars can be an unknown color.
	SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 0);	// Use black
	SDL_RenderClear(sdl_renderer);						// Clear the display
	frame_stats::add(frame_stats::CLEAR, stats_t);

	// We're about to work with sdl_update_video_rect, so stop other threads from
	// modifying it!
	stats_t = frame_stats::now();
	LOCK_PALETTE;
	SDL_LockMutex(sdl_update_video_mutex);
	frame_stats::add(frame_stats::LOCK_WAIT, stats_t);
    // Convert from the guest OS' pixel format, to the host OS' texture, if necessary.
    if (host_surface != guest_surface &&
		host_surface != NULL &&
		guest_surface != NULL)
	{
		SDL_Rect destRect = sdl_update_video_rect;
		frame_stats::Timer stats_convert(frame_stats::CONVERT);
		const bool result = convert_rect(sdl_update_video_rect) ||
			SDL_BlitSurface(guest_surface, &sdl_update_video_rect, host_surface, &destRect);
		if (!result) {
			SDL_UnlockMutex(sdl_update_video_mutex);
			UNLOCK_PALETTE;
			return -1;
		}
	}
	UNLOCK_PALETTE; // passed potential deadlock, can unlock palette
#ifdef ENABLE_SEAMLESS
	seamless_host_frame(true);
#endif
	
	// Update the host OS' texture
	SDL_Rect rect = sdl_update_video_rect;
	const uint8 *mask = NULL;		// Seamless mode: the mask at this display's top left, or none
	int mask_stride = 0;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode) {
		// The mask covers the canvas; this window shows the main display
		mask_stride = seamless_canvas.empty() ? host_surface->w : seamless_cw;
		mask = seamless::Mask();
		if (!seamless_canvas.empty() && (host_surface->w != seamless_cmw || host_surface->h != seamless_cmh))
			mask = NULL;			// The main display is changing size; the canvas follows at the next tick
		if (mask)
			mask += (size_t)seamless_my * mask_stride + seamless_mx;
	}
#endif
	SDL_Texture *texture = sdl_texture;
	uint64 bytes = (uint64)rect.w * rect.h * 4;
	const uint64 stats_faults = frame_stats::faults();
	stats_t = frame_stats::now();
#ifdef SDL_PLATFORM_MACOS
	// The guest's gamma ramp is applied to the pixels as they are copied
	// (upload_rect()), so a frame shown through one is not drawn from its
	// own memory: it goes by sdl_texture, all of it the first time
	const bool direct = direct_frame && !mask && host_surface->pixels == direct_pixels && !gamma_lut_on();
	if (direct) {
		bytes = 0;					// Nothing to upload: the GPU reads the frame itself
		direct_texture_old = true;
	} else if (direct_frame && direct_texture_old) {
		direct_texture_old = false;
		rect = SDL_Rect{0, 0, host_surface->w, host_surface->h};
		bytes = (uint64)rect.w * rect.h * 4;
	}
	if (direct) {
		// Drawn below
	} else if (kept_texture[0]) {
		const int i = kept_next;
		int pitch;
		uint8 *base = (uint8 *)frame_buffer_lock_osx(kept_buffer[i], &pitch);
		if (!base) {
			SDL_UnlockMutex(sdl_update_video_mutex);
			return -1;
		}
		frame_stats::add(frame_stats::UP_LOCK, stats_t);
		const uint64 stats_copy = frame_stats::now();
		const uint32 seq0 = frame_write_seq.load();
		bytes = 0;
		auto put = [&](const SDL_Rect &r) {
			upload_rect(r, base + (size_t)r.y * pitch + r.x * 4, pitch, mask, mask_stride);
			bytes += (uint64)r.w * r.h * 4;
		};
		const bool restart = kept_whole[0] && kept_whole[1];
		if (kept_whole[i]) {
			put(SDL_Rect{0, 0, host_surface->w, host_surface->h});
			kept_whole[i] = false;
		} else if (SDL_RectEmpty(&kept_last) || rect_holds(rect, kept_last))
			put(rect);
		else if (rect_holds(kept_last, rect))
			put(kept_last);
		else {
			// What the last present wrote into the other one, then this
			// present's rectangle
			put(kept_last);
			put(rect);
		}
		if (kept_check)
			kept_check_frame(base, pitch, mask, mask_stride, seq0, rect, restart);
		frame_stats::add(frame_stats::UP_COPY, stats_copy);
		const uint64 stats_unlock = frame_stats::now();
		frame_buffer_unlock_osx(kept_buffer[i]);
		frame_stats::add(frame_stats::UP_UNLOCK, stats_unlock);
		kept_last = rect;
		kept_next = i ^ 1;
		texture = kept_texture[i];
	} else
#endif
	{
		uint8 *dst;
		int pitch;
		if (!SDL_LockTexture(sdl_texture, &rect, (void **)&dst, &pitch)) {
			SDL_UnlockMutex(sdl_update_video_mutex);
			return -1;
		}
		frame_stats::add(frame_stats::UP_LOCK, stats_t);
		const uint64 stats_copy = frame_stats::now();
		upload_rect(rect, dst, pitch, mask, mask_stride);
		frame_stats::add(frame_stats::UP_COPY, stats_copy);
		const uint64 stats_unlock = frame_stats::now();
		SDL_UnlockTexture(sdl_texture);
		frame_stats::add(frame_stats::UP_UNLOCK, stats_unlock);
	}
	frame_stats::add(frame_stats::UPLOAD, stats_t);
	frame_stats::uploaded(bytes, stats_faults);
#ifdef ENABLE_SEAMLESS
	if (seamless_mode) {
		// The overlay takes clicks where the mask is set, and in the
		// padding above the guest menu bar. It may show anything anywhere
		// (drag outlines, menus), so its shape is set solid, and changed
		// only after the renderer has taken it over, which it does when
		// it next presents: a new shape is left alone for one redraw.
		const int mask_w = host_surface->w;
		static int last_shape = -1;
#ifdef SDL_PLATFORM_WINDOWS
		// Clear until written: a solid region shows the whole overlay
		SDL_Surface *shape = seamless::HostShape(sdl_window, false, seamless_shape_reset);
		bool shape_changed = false;
#else
		SDL_Surface *shape = seamless::HostShape(sdl_window, true, seamless_shape_reset);
#endif
		seamless_shape_reset = false;
		if (seamless::HostShapeGeneration(sdl_window) != last_shape) {
			last_shape = seamless::HostShapeGeneration(sdl_window);
			seamless_shape_fill = true;				// Ask for another redraw
		} else if (shape && mask && shape->w >= mask_w && shape->h >= host_surface->h + seamless_shown_rows) {
			int sx = sdl_update_video_rect.x, sy = sdl_update_video_rect.y, sw = sdl_update_video_rect.w, sh = sdl_update_video_rect.h;
			// While the button is held or a menu is open, the overlay takes
			// the mouse everywhere: the whole shape is solid then (and in
			// program mode, see seamless_shape_held)
			const bool hold = seamless_shape_held();
			if (hold) {
				if (!seamless_shape_whole || seamless_shape_fill)
					memset(shape->pixels, 0xff, (size_t)shape->pitch * shape->h);
				seamless_shape_whole = true;
				seamless_shape_fill = false;
				sw = sh = 0;
			} else if (seamless_shape_whole) {
				seamless_shape_whole = false;
				seamless_shape_fill = true;
			}
			if (seamless_shape_fill) {				// New shape: fill all of it
				seamless_shape_fill = false;
				sx = 0; sy = 0; sw = mask_w; sh = host_surface->h;
				for (int y = 0; y < seamless_shown_rows; y++)
					memset((uint8 *)shape->pixels + (size_t)y * shape->pitch, 0xff, (size_t)shape->w * 4);
			}
			for (int y = sy; y < sy + sh; y++) {
				const uint8 *m = mask + (size_t)y * mask_stride;
				uint32_t *sp = (uint32_t *)((uint8 *)shape->pixels + (size_t)(y + seamless_shown_rows) * shape->pitch);
				for (int x = sx; x < sx + sw; x++) {
					const uint32_t v = m[x] ? 0xffffffff : 0;
#ifdef SDL_PLATFORM_WINDOWS
					if (sp[x] != v)
						shape_changed = true;
#endif
					sp[x] = v;
				}
			}
#ifdef SDL_PLATFORM_WINDOWS
			// The region is made from the shape only when it is set
			if (shape_changed)
				seamless::HostShapeCommit(sdl_window);
#endif
		}
	}
#endif

    // We are done working with pixels in host_surface.  Reset sdl_update_video_rect, then let
    // other threads modify it, as-needed.
    sdl_update_video_rect.x = 0;
    sdl_update_video_rect.y = 0;
    sdl_update_video_rect.w = 0;
    sdl_update_video_rect.h = 0;
    SDL_UnlockMutex(sdl_update_video_mutex);

    // Copy the texture to the display
	stats_t = frame_stats::now();
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && seamless_shown_rows > 0) {
		// The guest menu bar is shorter than the host's. The rows above it
		// are filled with black, so that the host menu bar is covered
		// completely; the guest menu bar itself is shown as it is.
		// Coordinates are logical: the guest screen plus the rows above it
		// (fewer or none in desktop mode's Space, see seamless_rows())
		const float out_w = (float)host_surface->w, out_h = (float)(host_surface->h + seamless_shown_rows);
		const float top = (float)seamless_shown_rows;
		const SDL_FRect dst = { 0, top, out_w, out_h - top };
		if (!SDL_RenderTexture(sdl_renderer, texture, NULL, &dst))
			return -1;
		const SDL_FRect band = { 0, 0, out_w, top };
		SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 255);
		SDL_RenderFillRect(sdl_renderer, &band);
	} else
#endif
#ifdef SDL_PLATFORM_MACOS
	if (direct) {
		// Our own draw, after what SDL has queued (the clear), into the
		// rectangle SDL_RenderTexture() would fill. No drawable (a hidden
		// window): nothing is drawn, as with SDL.
		SDL_FRect to;
		int out_w = 0, out_h = 0;
		SDL_FlushRenderer(sdl_renderer);
		if (!SDL_GetRenderLogicalPresentationRect(sdl_renderer, &to) || !SDL_GetCurrentRenderOutputSize(sdl_renderer, &out_w, &out_h))
			return -1;
		frame_direct_draw_osx(direct_frame, SDL_GetRenderMetalCommandEncoder(sdl_renderer), to.x, to.y, to.w, to.h, out_w, out_h);
	} else
#endif
    if (!SDL_RenderTexture(sdl_renderer, texture, NULL, NULL)) {
		return -1;
	}
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		seamless_draw_blank_menubar(host_surface->w, host_surface->h, seamless_shown_rows);
#endif
	frame_stats::add(frame_stats::RENDER, stats_t);
#ifdef SDL_PLATFORM_MACOS
	if ((kept_check && texture != sdl_texture) || (direct_check && direct_frame))
		kept_check_readback();
#endif

    // Update the display
	stats_t = frame_stats::now();
	SDL_RenderPresent(sdl_renderer);
	frame_stats::add(frame_stats::RENDER_PRESENT, stats_t);
    
    // Indicate success to the caller!
    return 0;
}

void update_sdl_video(SDL_Surface *s, int numrects, SDL_Rect *rects)
{
    // TODO: make sure SDL_Renderer resources get displayed, if and when
    // MacsBug is running (and VideoInterrupt() might not get called)
    
    SDL_LockMutex(sdl_update_video_mutex);
    for (int i = 0; i < numrects; ++i) {
		SDL_GetRectUnion(&sdl_update_video_rect, &rects[i], &sdl_update_video_rect);
#ifdef ENABLE_SEAMLESS
		SDL_GetRectUnion(&seamless_changed_rect, &rects[i], &seamless_changed_rect);
#endif
    }
    SDL_UnlockMutex(sdl_update_video_mutex);
}

void update_sdl_video(SDL_Surface *s, Sint32 x, Sint32 y, Sint32 w, Sint32 h)
{
    SDL_Rect temp = {x, y, w, h};
    update_sdl_video(s, 1, &temp);
}

#ifdef SHEEPSHAVER
// SheepRazor: the guest's cursor as the host pointer. The driver (video.cpp)
// decodes each cursor the guest sets, declines those the host cannot show
// exactly (QuickDraw then draws them into the frame), and calls
// video_set_cursor() when the cursor, its hot spot or its visibility changes.
// apply_host_cursor() makes the host match, on the main thread, which SDL's
// cursor functions need. It alone shows or hides the host pointer over the
// guest screen: shown while the guest shows a cursor the driver accepted and
// the mouse is not grabbed; hidden otherwise, when the guest draws its own
// cursor or shows none. CURSOR_DUMP=directory saves each image given to SDL
// as a BMP file.
static SDL_Mutex *cursor_mutex = NULL;
static video_cursor cursor_want;			// What the driver wants shown
static bool cursor_want_visible = false;
static bool cursor_apply_queued = false;
static bool cursor_want_arrow = false;		// The host's own arrow instead (host_arrow())
static video_cursor cursor_built;			// What sdl_cursor shows
static float cursor_built_scale = 0, cursor_built_density = 0;
static int cursor_host_shown = -1;
static bool cursor_arrow_set = false;		// The host's arrow is the cursor set
// The gamma ramp for the cursor's colours, as a video card put its hardware
// cursor through it at any depth (under cursor_mutex; see gamma_lut)
static uint8 cursor_lut[3][256];
static bool cursor_lut_set = false;
static uint32 cursor_lut_gen = 0, cursor_built_lut_gen = 0;

// Window points per guest pixel
static float cursor_scale(void)
{
	int w = 0, h = 0;
	if (!sdl_window || !drv || !SDL_GetWindowSize(sdl_window, &w, &h) || w <= 0 || h <= 0)
		return 1;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && drv->VIDEO_MODE_X > 0) {
		// The overlay shows the rows above the guest screen too
		const seamless::FitRect f = seamless::FitScreen(w, h, SDL_GetWindowPixelDensity(sdl_window), drv->VIDEO_MODE_X,
			drv->VIDEO_MODE_Y + seamless_rows(drv->VIDEO_MODE_Y), PrefsFindBool("scale_integer"));
		return f.w / drv->VIDEO_MODE_X;
	}
#endif
	return std::min((float)w / drv->VIDEO_MODE_X, (float)h / drv->VIDEO_MODE_Y);
}

static bool same_cursor(const video_cursor &a, const video_cursor &b)
{
	return a.width == b.width && a.height == b.height && a.hot_x == b.hot_x && a.hot_y == b.hot_y &&
		memcmp(a.argb, b.argb, a.width * a.height * sizeof(a.argb[0])) == 0;
}

// The cursor at scale, each guest pixel a block of host pixels
static SDL_Surface *cursor_surface(const video_cursor &c, float scale, const uint8 (*lut)[256])
{
	const int w = std::max(1, (int)lroundf(c.width * scale)), h = std::max(1, (int)lroundf(c.height * scale));
	SDL_Surface *s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
	if (!s)
		return NULL;
	for (int y = 0; y < h; y++) {
		Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
		const int sy = std::min(c.height - 1, (int)(y / scale));
		for (int x = 0; x < w; x++) {
			Uint32 v = c.argb[sy * c.width + std::min(c.width - 1, (int)(x / scale))];
			if (lut)
				v = (v & 0xff000000) | ((Uint32)lut[0][(v >> 16) & 0xff] << 16) | ((Uint32)lut[1][(v >> 8) & 0xff] << 8) | lut[2][v & 0xff];
			row[x] = v;
		}
	}
	return s;
}

static void dump_cursor_surface(SDL_Surface *s, uint32 serial, const char *kind)
{
	static bool tried = false;
	static const char *dir = NULL;
	if (!tried) {
		tried = true;
		dir = getenv("CURSOR_DUMP");
	}
	if (!dir || !s)
		return;
	char name[1024];
	snprintf(name, sizeof(name), "%s/cursor-%u-%s-%dx%d.bmp", dir, serial, kind, s->w, s->h);
	if (!SDL_SaveBMP(s, name))
		CursorLog(" could not save %s: %s", name, SDL_GetError());
}

static bool is_cursor_in_mac_screen();

static void SDLCALL apply_host_cursor(void *)
{
	static video_cursor want;		// Large; not on the stack
	static uint8 lut[3][256];
	SDL_LockMutex(cursor_mutex);
	want = cursor_want;
	const uint32 lut_gen = cursor_lut_gen;
	const bool lut_set = cursor_lut_set;
	if (lut_set)
		memcpy(lut, cursor_lut, sizeof(lut));
	const bool visible = cursor_want_visible;
	const bool arrow = cursor_want_arrow;
	cursor_apply_queued = false;
	SDL_UnlockMutex(cursor_mutex);
	if (!sdl_window)
		return;

	bool shown = want.width > 0 && visible && !mouse_grabbed;
	bool new_image = false;
	if (want.width > 0) {
		const float scale = cursor_scale(), density = SDL_GetWindowPixelDensity(sdl_window);
		if (!sdl_cursor || scale != cursor_built_scale || density != cursor_built_density || !same_cursor(want, cursor_built)
			|| lut_gen != cursor_built_lut_gen) {
			// At the window's scale, and at its pixel density for sharp
			// edges on a high-density display
			SDL_Surface *s = cursor_surface(want, scale, lut_set ? lut : NULL);
			SDL_Surface *alt = density > 1 ? cursor_surface(want, scale * density, lut_set ? lut : NULL) : NULL;
			if (s && alt)
				SDL_AddSurfaceAlternateImage(s, alt);
			SDL_Cursor *c = s ? SDL_CreateColorCursor(s, (int)(want.hot_x * scale), (int)(want.hot_y * scale)) : NULL;
			if (c) {
				if (!arrow)
					SDL_SetCursor(c);
				if (sdl_cursor)
					SDL_DestroyCursor(sdl_cursor);
				sdl_cursor = c;
				cursor_built = want;
				cursor_built_scale = scale;
				cursor_built_density = density;
				cursor_built_lut_gen = lut_gen;
				new_image = true;
				CursorLog(" #%u on the host: %d x %d at scale %g (density %g), hot spot %d,%d", want.serial,
					s->w, s->h, scale, density, (int)(want.hot_x * scale), (int)(want.hot_y * scale));
				if (lut_set)
					CursorLog(" #%u: its colours through the gamma ramp", want.serial);
				char kind[2][32] = { "1x", "hd" };
				if (lut_set) {					// Through a gamma ramp: each one its own file
					snprintf(kind[0], sizeof(kind[0]), "1x-ramp%u", lut_gen);
					snprintf(kind[1], sizeof(kind[1]), "hd-ramp%u", lut_gen);
				}
				dump_cursor_surface(s, want.serial, kind[0]);
				dump_cursor_surface(alt, want.serial, kind[1]);
			} else {
				// The guest expects the host to draw this one: say so loudly
				fprintf(stderr, "Cursor: could not make a host cursor: %s\n", SDL_GetError());
				CursorLog(" #%u: could not make a host cursor: %s", want.serial, SDL_GetError());
				shown = false;
			}
			SDL_DestroySurface(alt);
			SDL_DestroySurface(s);
		}
	}
	if (arrow != cursor_arrow_set) {
		if (arrow)
			SDL_SetCursor(SDL_GetDefaultCursor());
		else if (sdl_cursor)
			SDL_SetCursor(sdl_cursor);
		cursor_arrow_set = arrow;
		CursorLog(" the host's own arrow %s", arrow ? "set: the mouse let go of by hand from a program" : "no longer set");
	}
	if (arrow && !mouse_grabbed)
		shown = true;
	if (shown)
		SDL_ShowCursor();
	else
		SDL_HideCursor();
	if ((int)shown != cursor_host_shown) {
		cursor_host_shown = shown;
		CursorLog(" host pointer %s over the guest screen", shown ? "shown" : "hidden");
	}
#ifdef WIN32
	// Windows apparently needs a mouse event to show a new cursor image (upstream)
	if (new_image && shown && is_cursor_in_mac_screen()) {
		float x, y;
		SDL_GetMouseState(&x, &y);
		SDL_WarpMouseInWindow(sdl_window, x, y);
	}
#else
	(void)new_image;
	(void)is_cursor_in_mac_screen;
#endif
}

// Bring the host pointer up to date: now on the main thread, or soon from
// another thread
static void request_host_cursor(void)
{
	if (!cursor_mutex)
		return;
	SDL_LockMutex(cursor_mutex);
	const bool queue = !cursor_apply_queued;
	cursor_apply_queued = true;
	SDL_UnlockMutex(cursor_mutex);
	if (queue && !SDL_RunOnMainThread(apply_host_cursor, NULL, false)) {
		SDL_LockMutex(cursor_mutex);
		cursor_apply_queued = false;
		SDL_UnlockMutex(cursor_mutex);
	}
}
#endif

void driver_base::set_video_mode(int flags, int pitch)
{
	if ((s = init_sdl_video(VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_DEPTH, flags, pitch)) == NULL)
		return;
#ifdef ENABLE_VOSF
	the_host_buffer = (uint8 *)s->pixels;
#endif
}

void driver_base::init()
{
	int pitch = VIDEO_MODE_X;
	switch (VIDEO_MODE_DEPTH) {
		case VIDEO_DEPTH_16BIT: pitch <<= 1; break;
		case VIDEO_DEPTH_32BIT: pitch <<= 2; break;
	}

	int aligned_height = (VIDEO_MODE_Y + 15) & ~15;

#ifdef ENABLE_VOSF
	use_vosf = true;
	// Allocate memory for frame buffer (SIZE is extended to page-boundary)
	the_buffer_size = page_extend((aligned_height + 2) * pitch);
	the_buffer = (uint8 *)vm_acquire_framebuffer(the_buffer_size);
	the_buffer_copy = (uint8 *)malloc(the_buffer_size);
	D(bug("the_buffer = %p, the_buffer_copy = %p, the_host_buffer = %p\n", the_buffer, the_buffer_copy, the_host_buffer));

	// Check whether we can initialize the VOSF subsystem and it's profitable
	if (!video_vosf_init(monitor)) {
		WarningAlert(GetString(STR_VOSF_INIT_ERR));
		use_vosf = false;
	}
	else if (!video_vosf_profitable()) {
		video_vosf_exit();
		printf("VOSF acceleration is not profitable on this platform, disabling it\n");
		use_vosf = false;
	}
    if (!use_vosf) {
		free(the_buffer_copy);
		vm_release(the_buffer, the_buffer_size);
		the_host_buffer = NULL;
	}
#endif
	if (!use_vosf) {
		// Allocate memory for frame buffer
		the_buffer_size = (aligned_height + 2) * pitch;
		the_buffer_copy = (uint8 *)calloc(1, the_buffer_size);
		the_buffer = (uint8 *)vm_acquire_framebuffer(the_buffer_size);
		memset(the_buffer, 0, the_buffer_size);
		D(bug("the_buffer = %p, the_buffer_copy = %p\n", the_buffer, the_buffer_copy));
	}

	set_video_mode(display_type == DISPLAY_SCREEN ? SDL_WINDOW_FULLSCREEN : 0, pitch);

	// Set frame buffer base
	set_mac_frame_buffer(monitor, VIDEO_MODE_DEPTH, true);

	adapt_to_video_mode();
	
	// set default B/W palette
	sdl_palette = SDL_CreatePalette(256);
	sdl_palette->colors[1] = (SDL_Color){ .r = 0, .g = 0, .b = 0, .a = 255 };
	SDL_SetSurfacePalette(s, sdl_palette);

	if (PrefsFindBool("init_grab")) grab_mouse();	// SheepRazor: with hardcursor too, which no longer rules out a grab
}

void driver_base::adapt_to_video_mode() {
	ADBSetRelMouseMode(mouse_grabbed);

	// Init blitting routines
	if (!s) return;
	const SDL_PixelFormatDetails *f = SDL_GetPixelFormatDetails(s->format);
	VisualFormat visualFormat;
	visualFormat.depth = sdl_depth_of_video_depth(VIDEO_MODE_DEPTH);
	visualFormat.Rmask = f->Rmask;
	visualFormat.Gmask = f->Gmask;
	visualFormat.Bmask = f->Bmask;
	Screen_blitter_init(visualFormat, true, mac_depth_of_video_depth(VIDEO_MODE_DEPTH));

	// Load gray ramp to 8->16/32 expand map
	if (!IsDirectMode(mode))
		for (int i=0; i<256; i++)
			ExpandMap[i] = SDL_MapRGB(f, NULL, i, i, i);


#ifdef SHEEPSHAVER
	// SheepRazor: colour cursors; in window mode, decline those with pixels
	// that invert the screen, which the host would draw black. Seamless mode
	// takes them, black, as its guest windows cannot show a cursor that
	// QuickDraw draws (see video_can_change_cursor()).
	if (!cursor_mutex)
		cursor_mutex = SDL_CreateMutex();
	video_cursor_caps = VIDEO_CURSOR_COLOR | VIDEO_CURSOR_EXACT;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		video_cursor_caps = VIDEO_CURSOR_COLOR;
#endif
	// Tell the video driver there's a change in cursor type
	if (private_data)
		private_data->cursorHardware = video_can_change_cursor();
#endif
	SDL_LockMutex(sdl_update_video_mutex);
	sdl_update_video_rect.x = 0;
	sdl_update_video_rect.y = 0;
	sdl_update_video_rect.w = VIDEO_MODE_X;
	sdl_update_video_rect.h = VIDEO_MODE_Y;
#ifdef ENABLE_SEAMLESS
	seamless_changed_rect = sdl_update_video_rect;
#endif
	SDL_UnlockMutex(sdl_update_video_mutex);
	
	// Show the guest's cursor at the new scale, or hide the host's
#ifdef SHEEPSHAVER
	video_set_cursor();
#else
	SDL_HideCursor();
#endif

	// Set window name/class
	set_window_name();

	// Everything went well
	init_ok = true;
}

driver_base::~driver_base()
{
	ungrab_mouse();
	restore_mouse_accel();

	delete_sdl_video_surfaces();	// This deletes instances of SDL_Surface and SDL_Texture
#ifdef ENABLE_SEAMLESS
	// The pointer is let go of until the next tick has the new mode
	if (seamless_mode && sdl_window && seamless_confined) {
		SDL_SetWindowMouseRect(sdl_window, NULL);
		seamless_confined = false;
	}
	// The overlay outlives a change of mode: init_sdl_video() resizes it.
	// VideoExit() deletes it.
	if (!seamless_mode)
#endif
	shutdown_sdl_video();			// This deletes SDL_Window, SDL_Renderer, in addition to
									// instances of SDL_Surface and SDL_Texture.

	// the_buffer shall always be mapped through vm_acquire_framebuffer()
	if (the_buffer != VM_MAP_FAILED) {
		D(bug(" releasing the_buffer at %p (%d bytes)\n", the_buffer, the_buffer_size));
		vm_release_framebuffer(the_buffer, the_buffer_size);
		the_buffer = NULL;
	}

	// Free frame buffer(s)
	if (!use_vosf) {
		if (the_buffer_copy) {
			free(the_buffer_copy);
			the_buffer_copy = NULL;
		}
	}
#ifdef ENABLE_VOSF
	else {
		if (the_buffer_copy) {
			D(bug(" freeing the_buffer_copy at %p\n", the_buffer_copy));
			free(the_buffer_copy);
			the_buffer_copy = NULL;
		}

		// Deinitialize VOSF
		video_vosf_exit();
	}
#endif

	SDL_ShowCursor();
}

// Palette has changed
void driver_base::update_palette(void)
{
	const VIDEO_MODE &mode = monitor.get_current_mode();

	if ((int)VIDEO_MODE_DEPTH <= VIDEO_DEPTH_8BIT) {
		SDL_SetSurfacePalette(s, sdl_palette);
		if (s == guest_surface && sdl_palette) {	// convert_rect() reads the colours at its next rectangle
			convert_lut_valid = true;
			convert_lut_stale = true;
		}
		SDL_LockMutex(sdl_update_video_mutex);
		sdl_update_video_rect.x = 0;
		sdl_update_video_rect.y = 0;
		sdl_update_video_rect.w = VIDEO_MODE_X;
		sdl_update_video_rect.h = VIDEO_MODE_Y;
#ifdef ENABLE_SEAMLESS
		seamless_changed_rect = sdl_update_video_rect;
#endif
		SDL_UnlockMutex(sdl_update_video_mutex);
	}
}

// Disable mouse acceleration
void driver_base::disable_mouse_accel(void)
{
}

// Restore mouse acceleration to original value
void driver_base::restore_mouse_accel(void)
{
}

// Toggle mouse grab
void driver_base::toggle_mouse_grab(void)
{
	if (mouse_grabbed)
		ungrab_mouse();
	else
		grab_mouse();
}

// The window's side of a grab: relative mode, and the title that says how to
// let go. On the main thread, as macOS wants for anything done to a window
// (a title set from the redraw thread, where the hotkey and the automatic
// grab run, raised an exception there). Done with the grab as it is when the
// main thread gets to it, so a grab and a release in quick succession end
// right; not waited for, as the main thread may itself be waiting for the
// redraw thread.
#ifdef ENABLE_SEAMLESS
// Seamless mode has many windows, and SDL keeps relative mode per window,
// in force while that window has the keyboard focus. A grab has to hold
// whichever of ours the user is in, so it goes on all of them; the VBL tick
// calls this too, for windows made while the mouse is grabbed. Main thread.
static void seamless_relative_everywhere(bool on)
{
	int n = 0, changed = 0;
	SDL_Window **ws = SDL_GetWindows(&n);
	if (!ws)
		return;
	for (int i = 0; i < n; i++)
		if (SDL_GetWindowRelativeMouseMode(ws[i]) != on) {
			SDL_SetWindowRelativeMouseMode(ws[i], on);
			changed++;
		}
	SDL_free(ws);
	if (changed)
		seamless::DebugLog("mouse: relative mode %s for %d of our %d windows", on ? "on" : "off", changed, n);
}
#endif

static void SDLCALL apply_mouse_grab(void *)
{
	if (!sdl_window)
		return;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		seamless_relative_everywhere(mouse_grabbed);
	else
#endif
	SDL_SetWindowRelativeMouseMode(sdl_window, mouse_grabbed);
	set_window_name();
}

// For testctl: the grab as it is (bit 0 grabbed, bit 1 let go with the
// hotkey), and letting go as the hotkey does
int VideoMouseGrabState(void)
{
	return (mouse_grabbed ? 1 : 0) | (mouse_let_go_by_hand ? 2 : 0);
}

void VideoMouseLetGo(void)
{
	mouse_let_go_by_hand = true;
}

// For testctl: whether SDL shows the host cursor over our windows
int VideoHostCursorShown(void)
{
	return SDL_CursorVisible() ? 1 : 0;
}

// The hotkey: grab the mouse, or let go. In seamless mode the host cursor is
// the guest's own, and a grab hides it and holds it still, leaving nothing on
// screen to show where the guest's pointer is. So there the hotkey only lets
// go, unless a program has replaced the ADB mouse handler: it reads the mouse
// itself (and draws its own pointer, if any), and is grabbed again after a
// let-go. Window mode grabs as before: the guest draws its cursor in the
// window then (SheepRazor: unless the host draws the guest's pointer, where
// grab_mouse refuses). Redraw thread, where the events are handled.
static void hotkey_mouse_grab(void)
{
	if (!drv)
		return;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && !mouse_grabbed && !ADBMouseHandlerReplaced()) {
		fprintf(stderr, "Mouse: not grabbed: in seamless mode the hotkey grabs only for a program that reads the mouse itself\n");
		seamless::DebugLog("mouse: hotkey: not grabbed, as no program has replaced the mouse handler");
		return;
	}
#endif
	const bool was_grabbed = mouse_grabbed;
	drv->toggle_mouse_grab();
	if (mouse_grabbed != was_grabbed)	// SheepRazor: a grab can be refused (grab_mouse)
		mouse_let_go_by_hand = !mouse_grabbed;
}

// For testctl: press the hotkey, at the redraw thread's next refresh
static volatile bool hotkey_grab_requested = false;

void VideoMouseHotkey(void)
{
	hotkey_grab_requested = true;
}

static void update_mouse_grab()
{
	SDL_RunOnMainThread(apply_mouse_grab, NULL, false);
}

#ifdef SHEEPSHAVER
// SheepRazor: in window mode, whether the guest shows a pointer that the
// host draws, which a grab would hide (grab_mouse). Never in seamless mode:
// every guest cursor is the host's there, and the grab is for programs that
// read the mouse themselves (hotkey_mouse_grab, auto_mouse_grab).
static bool pointer_on_host_in_window(void)
{
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		return false;
#endif
	return video_cursor_on_host;
}
#endif

// Grab mouse, switch to relative mouse mode
void driver_base::grab_mouse(void)
{
#ifdef SHEEPSHAVER
	// SheepRazor: in window mode, not while the guest shows a pointer that
	// the host draws. Relative mode hides the host pointer, and QuickDraw,
	// which has left that pointer to the host, would draw nothing until the
	// guest next changes its cursor. A program's grab comes when the guest
	// hides its pointer or shows one that QuickDraw draws (auto_mouse_grab).
	if (!mouse_grabbed && pointer_on_host_in_window()) {
		fprintf(stderr, "Mouse: not grabbed while the host draws the guest's pointer\n");
		return;
	}
#endif
	if (!mouse_grabbed) {
		mouse_grabbed = true;
		update_mouse_grab();
		disable_mouse_accel();
		ADBSetRelMouseMode(true);
#ifdef SHEEPSHAVER
		// SheepRazor: relative mode hides the host pointer, and the guest's
		// pointer moves apart from it: the guest draws the cursors it sets
		// from now on
		video_cursor_hidden = true;
		request_host_cursor();
#endif
	}
}

// Ungrab mouse, switch to absolute mouse mode
void driver_base::ungrab_mouse(void)
{
	if (mouse_grabbed) {
		mouse_grabbed = false;
		update_mouse_grab();
		restore_mouse_accel();
		ADBSetRelMouseMode(false);
#ifdef SHEEPSHAVER
		video_cursor_hidden = false;
		request_host_cursor();
#endif
	}
}

/*
 *  Initialization
 */

// Init keycode translation table
static void keycode_init(void)
{
	bool use_kc = PrefsFindBool("keycodes");
	if (use_kc) {

		// Get keycode file path from preferences
		const char *kc_path = PrefsFindString("keycodefile");

		// Open keycode table
		FILE *f = fopen(kc_path && *kc_path ? kc_path : KEYCODE_FILE_NAME, "r");
		if (f == NULL) f = fopen(KEYCODE_FILE_NAME2, "r");
		if (f == NULL) {
			char str[256];
			snprintf(str, sizeof(str), GetString(STR_KEYCODE_FILE_WARN), kc_path ? kc_path : KEYCODE_FILE_NAME, strerror(errno));
			WarningAlert(str);
			return;
		}

		// Default translation table
		for (int i=0; i<256; i++)
			keycode_table[i] = CODE_INVALID;

		// Search for server vendor string, then read keycodes
		const char * video_driver = SDL_GetCurrentVideoDriver();
		bool video_driver_found = false;
		char line[256];
		int n_keys = 0;
		while (fgets(line, sizeof(line) - 1, f)) {
			// Read line
			int len = strlen(line);
			if (len == 0)
				continue;
			line[len-1] = 0;

			// Comments begin with "#" or ";"
			if (line[0] == '#' || line[0] == ';' || line[0] == 0)
				continue;

			if (video_driver_found) {
				// Skip aliases as long as we have read keycodes yet
				// Otherwise, it's another mapping and we have to stop
				static const char sdl_str[] = "sdl";
				if (strncmp(line, sdl_str, sizeof(sdl_str) - 1) == 0 && n_keys == 0)
					continue;

				// Read keycode
				int x_code, mac_code;
				if (sscanf(line, "%d %d", &x_code, &mac_code) == 2)
					keycode_table[x_code & 0xff] = mac_code, n_keys++;
				else
					break;
			} else {
				// Search for SDL video driver string
				static const char sdl_str[] = "sdl";
				if (strncmp(line, sdl_str, sizeof(sdl_str) - 1) == 0) {
					char *p = line + sizeof(sdl_str);
					if (video_driver && strstr(video_driver, p) == video_driver)
						video_driver_found = true;
				}
			}
		}

		// Keycode file completely read
		fclose(f);
		use_keycodes = video_driver_found;

		// Vendor not found? Then display warning
		if (!video_driver_found) {
			char str[256];
			snprintf(str, sizeof(str), GetString(STR_KEYCODE_VENDOR_WARN), video_driver ? video_driver : "", kc_path ? kc_path : KEYCODE_FILE_NAME);
			WarningAlert(str);
			return;
		}

		D(bug("Using SDL/%s keycodes table, %d key mappings\n", video_driver ? video_driver : "", n_keys));
	}
}

// Open display for current mode
bool SDL_monitor_desc::video_open(void)
{
	D(bug("video_open()\n"));
#if DEBUG
	const VIDEO_MODE &mode = get_current_mode();
	D(bug("Current video mode:\n"));
	D(bug(" %dx%d (ID %02x), %d bpp\n", VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_RESOLUTION, 1 << (VIDEO_MODE_DEPTH & 0x0f)));
#endif

	// Create display driver object of requested type
	drv = new(std::nothrow) driver_base(*this);
	if (drv == NULL)
		return false;
	drv->init();
	if (!drv->init_ok) {
		delete drv;
		drv = NULL;
		return false;
	}

#ifdef WIN32
	// Chain in a new message handler for WM_DEVICECHANGE
	HWND the_window = GetMainWindowHandle();
	sdl_window_proc = (WNDPROC)GetWindowLongPtr(the_window, GWLP_WNDPROC);
	SetWindowLongPtr(the_window, GWLP_WNDPROC, (LONG_PTR)windows_message_handler);
#endif

	// Initialize VideoRefresh function
	VideoRefreshInit();

	// Lock down frame buffer
	LOCK_FRAME_BUFFER;

	// Start redraw/input thread
#ifndef USE_CPU_EMUL_SERVICES
#ifdef SHEEPSHAVER
	if (!vbl_wake_sem) {
		const char *e = getenv("SS_FRAME_WAKE");
		if (!(e && strcmp(e, "timer") == 0))
			vbl_wake_sem = SDL_CreateSemaphore(0);
	}
#endif
	redraw_thread_cancel = false;
	redraw_thread_active = ((redraw_thread = SDL_CreateThread(redraw_func, "Redraw Thread", NULL)) != NULL);
	if (!redraw_thread_active) {
		printf("FATAL: cannot create redraw thread\n");
		return false;
	}
#else
	redraw_thread_active = true;
#endif
	return true;
}

#ifdef SHEEPSHAVER
bool VideoInit(void)
{
	const bool classic = false;
#else
bool VideoInit(bool classic)
{
#endif
	classic_mode = classic;

#ifdef ENABLE_VOSF
	// Zero the mainBuffer structure
	mainBuffer.dirtyPages = NULL;
	mainBuffer.pageInfo = NULL;
#endif

	// Create Mutexes
	if ((sdl_events_lock = SDL_CreateMutex()) == NULL)
		return false;
	if ((sdl_palette_lock = SDL_CreateMutex()) == NULL)
		return false;
	if ((frame_buffer_lock = SDL_CreateMutex()) == NULL)
		return false;

	// Init keycode translation
	keycode_init();

	// Read prefs
	frame_skip = PrefsFindInt32("frameskip");
#ifdef SHEEPSHAVER
	video_gamma_shown = PrefsFindBool("gamma");
#endif
	mouse_wheel_mode = PrefsFindInt32("mousewheelmode");
	mouse_wheel_lines = PrefsFindInt32("mousewheellines");
	mouse_wheel_reverse = mouse_wheel_lines < 0;
	if (mouse_wheel_reverse) mouse_wheel_lines = -mouse_wheel_lines;

	// Get screen mode from preferences
	migrate_screen_prefs();
	const char *mode_str = NULL;
	if (classic_mode)
		mode_str = "win/512/342";
	else
		mode_str = PrefsFindString("screen");

	// Determine display type and default dimensions
	int default_width, default_height;
	if (classic) {
		default_width = 512;
		default_height = 384;
	}
	else {
		default_width = 640;
		default_height = 480;
	}
	display_type = DISPLAY_WINDOW;
	if (mode_str) {
		if (sscanf(mode_str, "win/%d/%d", &default_width, &default_height) == 2)
			display_type = DISPLAY_WINDOW;
		else if (sscanf(mode_str, "dga/%d/%d", &default_width, &default_height) == 2)
			display_type = DISPLAY_SCREEN;
#ifdef VIDEO_CHROMAKEY
		else if (strncmp(mode_str, "chromakey", 9) == 0) {
			display_type = DISPLAY_CHROMAKEY;
			default_width = sdl_display_width();
			default_height = sdl_display_height();
		}
#endif
#ifdef ENABLE_SEAMLESS
		else if (strncmp(mode_str, "seamless", 8) == 0) {
			// One borderless, transparent window covering the display; the
			// guest screen is the size of the display.
			seamless_mode = true;
			seamless_per_window = strncmp(mode_str, "seamless/overlay", 16) != 0;
			seamless::SetPerWindow(seamless_per_window);
#ifdef SDL_PLATFORM_MACOS
			// Without "displays N" the guest gets one display per host
			// display, up to four, as there are now: the name registry
			// that gives the guest its displays is built once, at startup.
			// (macOS only: other hosts have not shown the others yet.)
			if (seamless_per_window && PrefsFindInt32("displays") == 0) {
				int n = 0;
				SDL_DisplayID *ids = SDL_GetDisplays(&n);
				SDL_free(ids);
				if (n > 4)
					n = 4;
				if (n > 1)
					PrefsReplaceInt32("displays", n);
				seamless::DebugLog("displays: %d on the host, so %d for the guest (prefs item \"displays\" not given)", n, n > 1 ? n : 1);
			}
#endif
			display_type = DISPLAY_CHROMAKEY;
			default_width = sdl_display_width();
			default_height = sdl_display_height();
			// On a display that refreshes faster than the guest's 60 Hz
			// tick, what the guest draws is put on the host twice per tick
			if (seamless_read_layout(seamless_layout)) {
				default_width = seamless_layout.w;
				default_height = seamless_layout.h;
				seamless_top = seamless_layout.top;
				seamless_fast_refresh = seamless_layout.fast;
			}
		}
#endif
	}
	if (default_width <= 0)
		default_width = sdl_display_width();
	else if (default_width > sdl_display_width())
		default_width = sdl_display_width();
	if (default_height <= 0)
		default_height = sdl_display_height();
	else if (default_height > sdl_display_height())
		default_height = sdl_display_height();

	// Mac screen depth follows X depth
	screen_depth = 32;
	const SDL_DisplayMode *desktop_mode = SDL_GetDesktopDisplayMode(0);
	if (desktop_mode != NULL) {
		screen_depth = SDL_BITSPERPIXEL(desktop_mode->format);
	}
	int default_depth;
	switch (screen_depth) {
	case 8:
		default_depth = VIDEO_DEPTH_8BIT;
		break;
	case 15: case 16:
		default_depth = VIDEO_DEPTH_16BIT;
		break;
	case 24: case 32:
		default_depth = VIDEO_DEPTH_32BIT;
		break;
	default:
		default_depth =  VIDEO_DEPTH_1BIT;
		break;
	}

	// Initialize list of video modes to try
	struct {
		int w;
		int h;
		int resolution_id;
	}
#ifdef SHEEPSHAVER
	// Omit Classic resolutions
	video_modes[] = {
		{   -1,   -1, 0x80 },
		{  640,  480, 0x81 },
		{  800,  600, 0x82 },
		{ 1024,  768, 0x83 },
		{ 1152,  870, 0x84 },
		{ 1280, 1024, 0x85 },
		{ 1600, 1200, 0x86 },
		{ 0, }
	};
#else
	video_modes[] = {
		{   -1,   -1, 0x80 },
		{  512,  384, 0x80 },
		{  640,  480, 0x81 },
		{  800,  600, 0x82 },
		{ 1024,  768, 0x83 },
		{ 1152,  870, 0x84 },
		{ 1280, 1024, 0x85 },
		{ 1600, 1200, 0x86 },
		{ 0, }
	};
#endif
	video_modes[0].w = default_width;
	video_modes[0].h = default_height;

	// Construct list of supported modes
	if (display_type == DISPLAY_WINDOW) {
		if (classic)
			add_mode(display_type, 512, 342, 0x80, 64, VIDEO_DEPTH_1BIT);
		else {
			for (int i = 0; video_modes[i].w != 0; i++) {
				const int w = video_modes[i].w;
				const int h = video_modes[i].h;
				if (i > 0 && (w >= default_width || h >= default_height))
					continue;
				for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
					add_mode(display_type, w, h, video_modes[i].resolution_id, TrivialBytesPerRow(w, (video_depth)d), d);
			}
#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
			add_window_standard_modes(default_depth);	// Prefs item "windowsizes"
#endif
		}
	} else if (display_type == DISPLAY_SCREEN || display_type == DISPLAY_CHROMAKEY) {
		for (int i = 0; video_modes[i].w != 0; i++) {
			const int w = video_modes[i].w;
			const int h = video_modes[i].h;
			if (i > 0 && (w >= default_width || h >= default_height))
				continue;
#ifdef ENABLE_SEAMLESS
			if (i > 0 && seamless_mode)
				continue;		// The display's own size, then the standard ones that fit (below)
#endif
			for (int d = VIDEO_DEPTH_1BIT; d <= default_depth; d++)
				add_mode(display_type, w, h, video_modes[i].resolution_id, TrivialBytesPerRow(w, (video_depth)d), d);
		}
#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
		if (seamless_mode && !VideoModes.empty()) {
			seamless_size_id = VideoModes[0].viAppleID;
			add_seamless_standard_modes(display_type, default_width, default_height, default_depth);
		}
#endif
	}

	if (VideoModes.empty()) {
		ErrorAlert(STR_NO_XVISUAL_ERR);
		return false;
	}

	// Find requested default mode with specified dimensions
	uint32 default_id;
	std::vector<VIDEO_MODE>::const_iterator i, end = VideoModes.end();
	for (i = VideoModes.begin(); i != end; ++i) {
		const VIDEO_MODE & mode = (*i);
		if (VIDEO_MODE_X == default_width && VIDEO_MODE_Y == default_height && VIDEO_MODE_DEPTH == default_depth) {
			default_id = VIDEO_MODE_RESOLUTION;
#ifdef SHEEPSHAVER
			std::vector<VIDEO_MODE>::const_iterator begin = VideoModes.begin();
			cur_mode = distance(begin, i);
#endif
			break;
		}
	}
	if (i == end) { // not found, use first available mode
		const VIDEO_MODE & mode = VideoModes[0];
		default_depth = VIDEO_MODE_DEPTH;
		default_id = VIDEO_MODE_RESOLUTION;
#ifdef SHEEPSHAVER
		cur_mode = 0;
#endif
	}

#ifdef SHEEPSHAVER
	for (int i = 0; i < VideoModes.size(); i++)
		VModes[i] = VideoModes[i];
	VideoInfo *p = &VModes[VideoModes.size()];
	p->viType = DIS_INVALID;        // End marker
	p->viRowBytes = 0;
	p->viXsize = p->viYsize = 0;
	p->viAppleMode = 0;
	p->viAppleID = 0;
#endif

#if DEBUG
	D(bug("Available video modes:\n"));
	for (i = VideoModes.begin(); i != end; ++i) {
		const VIDEO_MODE & mode = (*i);
		int bits = 1 << VIDEO_MODE_DEPTH;
		if (bits == 16)
			bits = 15;
		else if (bits == 32)
			bits = 24;
		D(bug(" %dx%d (ID %02x), %d colors\n", VIDEO_MODE_X, VIDEO_MODE_Y, VIDEO_MODE_RESOLUTION, 1 << bits));
	}
#endif

	int color_depth = get_customized_color_depth(default_depth);

	D(bug("Return get_customized_color_depth %d\n", color_depth));

	// Create SDL_monitor_desc for this (the only) display
	SDL_monitor_desc *monitor = new SDL_monitor_desc(VideoModes, (video_depth)color_depth, default_id);
	VideoMonitors.push_back(monitor);

	// Open display
	return monitor->video_open();
}


/*
 *  Deinitialization
 */

// Close display
void SDL_monitor_desc::video_close(void)
{
	D(bug("video_close()\n"));

#ifdef WIN32
	// Remove message handler for WM_DEVICECHANGE
	HWND the_window = GetMainWindowHandle();
	SetWindowLongPtr(the_window, GWLP_WNDPROC, (LONG_PTR)sdl_window_proc);
#endif

	// Stop redraw thread
#ifndef USE_CPU_EMUL_SERVICES
	if (redraw_thread_active) {
		redraw_thread_cancel = true;
		SDL_WaitThread(redraw_thread, NULL);
	}
#endif
	redraw_thread_active = false;

	// Unlock frame buffer
	UNLOCK_FRAME_BUFFER;
	D(bug(" frame buffer unlocked\n"));

	// Close display
	delete drv;
	drv = NULL;
}

void VideoExit(void)
{
	// Close displays
	vector<monitor_desc *>::iterator i, end = VideoMonitors.end();
	for (i = VideoMonitors.begin(); i != end; ++i)
		dynamic_cast<SDL_monitor_desc *>(*i)->video_close();

#ifdef ENABLE_SEAMLESS
	seamless::HostExit();
#endif

	// Destroy SDL video window
	delete_sdl_video_window();

	// Destroy locks
	if (frame_buffer_lock)
		SDL_DestroyMutex(frame_buffer_lock);
	if (sdl_palette_lock)
		SDL_DestroyMutex(sdl_palette_lock);
	if (sdl_events_lock)
		SDL_DestroyMutex(sdl_events_lock);
}


/*
 *  Close down full-screen mode (if bringing up error alerts is unsafe while in full-screen mode)
 */

void VideoQuitFullScreen(void)
{
	D(bug("VideoQuitFullScreen()\n"));
	quit_full_screen = true;
}

static void ApplyGammaRamp() {
// gamma functionarity has been removed from SDL3
}

static void do_toggle_fullscreen(void)
{
#ifndef USE_CPU_EMUL_SERVICES
	// pause redraw thread
	thread_stop_ack = false;
	thread_stop_req = true;
	while (!thread_stop_ack) ;
#endif

	// Apply fullscreen
	if (sdl_window) {
		if (display_type == DISPLAY_SCREEN) {
			display_type = DISPLAY_WINDOW;
			SDL_SetWindowFullscreen(sdl_window, false);
			const VIDEO_MODE &mode = drv->mode;
			float m = get_mag_rate();
			SDL_SetWindowSize(sdl_window, m * VIDEO_MODE_X, m * VIDEO_MODE_Y);
#ifndef SDL_PLATFORM_MACOS
			SDL_SetWindowPosition(sdl_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
#endif
		} else {
			display_type = DISPLAY_SCREEN;
			SDL_SetWindowFullscreen(sdl_window, true);
#ifdef SDL_PLATFORM_MACOS
			set_menu_bar_visible_osx(false);
#endif
		}
		SDL_SyncWindow(sdl_window);
	}

	// switch modes
	drv->adapt_to_video_mode();

	// reset the palette
#ifdef SHEEPSHAVER
	video_set_palette();
#endif
	ApplyGammaRamp();
	drv->update_palette();

	// reset the video refresh handler
	VideoRefreshInit();

	// while SetVideoMode is happening, control key up may be missed
	ADBKeyUp(0x36);
	
	// resume redraw thread
	toggle_fullscreen = false;
#ifndef USE_CPU_EMUL_SERVICES
	thread_stop_req = false;
#endif
}

/*
 *  Mac VBL interrupt
 */

/*
 *  Execute video VBL routine
 */

static bool is_fullscreen(SDL_Window * window)
{
#ifdef SDL_PLATFORM_MACOS
	// On OSX, SDL, at least as of 2.0.5 (and possibly beyond), does not always
	// report changes to fullscreen via the SDL_WINDOW_FULLSCREEN flag.
	// (Example: https://bugzilla.libsdl.org/show_bug.cgi?id=3766 , which
	// involves fullscreen/windowed toggles via window-manager UI controls).
	// Until it does, or adds a facility to do so, we'll use a platform-specific
	// code path to detect fullscreen changes.
	return is_fullscreen_osx(sdl_window);
#else
	if (!window) {
		return false;
	}
	const Uint32 sdl_window_flags = SDL_GetWindowFlags(sdl_window);
	return (sdl_window_flags & SDL_WINDOW_FULLSCREEN) != 0;
#endif
}

#if defined(SHEEPSHAVER) && defined(ENABLE_SEAMLESS)
// A display after the first at 1 to 16 bits: bring its part of the canvas up
// to date. Only the rows that differ from the shadow are converted, and in
// them only the pixels from the first byte that differs to the last. All of
// it after the canvas has been laid out anew, and at 1 to 8 bits after the
// guest has set the display's colours. x0..x1 and y0..y1 grow to take in
// what changed, in the display's own coordinates.
static void seamless_convert_extra(const SeamlessExtra &e, const uint8 *src, int &x0, int &x1, int &y0, int &y1)
{
	extern uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal);
	SeamlessShadow &s = seamless_shadow[e.index];
	const size_t size = (size_t)e.row_bytes * e.h;
	bool all = s.layout != seamless_canvas_layouts || s.raw.size() != size;
	if (all) {
		s.raw.assign(size, 0);
		s.layout = seamless_canvas_layouts;
	}
	const int bits = 1 << (e.depth_mode - APPLE_1_BIT);		// 1, 2, 4, 8 or 16
	if (bits <= 8) {
		int row_bytes = 0;
		if (all || VideoExtraColours(e.index, row_bytes, NULL) != s.pal_gen) {
			rgb_color p[256];
			s.pal_gen = VideoExtraColours(e.index, row_bytes, p);
			for (int k = 0; k < 256; k++) {
				uint8 *c = (uint8 *)&s.pal[k];
				c[0] = 0; c[1] = p[k].red; c[2] = p[k].green; c[3] = p[k].blue;
			}
			all = true;
		}
	}
	const int used = (e.w * bits + 7) / 8;		// Bytes of a row that hold pixels
	const int per = bits <= 8 ? 8 / bits : 1, mask = (1 << bits) - 1;
	uint8 *raw = &s.raw[0];
	for (int y = 0; y < e.h; y++, src += e.row_bytes, raw += e.row_bytes) {
		int l = 0, r = used - 1;
		if (!all) {
			if (memcmp(raw, src, used) == 0)
				continue;
			while (raw[l] == src[l]) l++;
			while (raw[r] == src[r]) r--;
		}
		memcpy(raw + l, src + l, r - l + 1);
		// The pixels those bytes hold
		const int l_px = l * 8 / bits, r_px = std::min(e.w - 1, (r * 8 + 7) / bits);
		uint32 *dst = &seamless_canvas[(size_t)(e.y + y) * seamless_cw + e.x];
		if (bits == 16) {						// xRRRRRGG GGGBBBBB, big-endian
			for (int x = l_px; x <= r_px; x++) {
				const int v = (raw[x * 2] << 8) | raw[x * 2 + 1];
				const int cr = (v >> 10) & 0x1f, cg = (v >> 5) & 0x1f, cb = v & 0x1f;
				uint8 *c = (uint8 *)(dst + x);
				c[0] = 0;
				c[1] = (cr << 3) | (cr >> 2);	// As SDL widens 5 bits for the first display
				c[2] = (cg << 3) | (cg >> 2);
				c[3] = (cb << 3) | (cb >> 2);
			}
		} else									// Indexed, the leftmost pixel in the high bits
			for (int x = l_px; x <= r_px; x++)
				dst[x] = s.pal[(raw[x / per] >> ((per - 1 - x % per) * bits)) & mask];
		if (l_px < x0) x0 = l_px;
		if (r_px > x1) x1 = r_px;
		if (y < y0) y0 = y;
		y1 = y;
	}
}

// Test channel (testctl "xd N canvas"): what the host is given for display
// 'index' (1 to 3), its part of the canvas, as a PPM file. Taken on the
// emulation thread at its next frame; the caller, on another thread, waits.
// Returns 0, or less when it could not be taken.
static std::atomic<int> seamless_shot_index(0);	// 0: nothing asked
static std::atomic<int> seamless_shot_result(0);	// 1 while it is to be taken
static char seamless_shot_path[1024];
int seamless_canvas_shot(int index, const char *path)
{
	if (index < 1 || index > 3 || seamless_shot_index.load())
		return -1;
	snprintf(seamless_shot_path, sizeof(seamless_shot_path), "%s", path);
	seamless_shot_result = 1;
	seamless_shot_index = index;
	for (int i = 0; i < 300 && seamless_shot_result.load() == 1; i++)
		SDL_Delay(10);
	int asked = index;
	if (seamless_shot_index.compare_exchange_strong(asked, 0))
		return -2;								// No frame came
	return seamless_shot_result;
}
static void seamless_canvas_shot_take(void)
{
	const int index = seamless_shot_index.load();
	if (!index)
		return;
	int result = -3;							// Not on the canvas
	for (size_t i = 0; i < seamless_extras.size(); i++) {
		const SeamlessExtra &e = seamless_extras[i];
		if (e.index != index)
			continue;
		FILE *f = fopen(seamless_shot_path, "wb");
		result = -4;
		if (!f)
			break;
		fprintf(f, "P6\n%d %d\n255\n", e.w, e.h);
		for (int y = 0; y < e.h; y++)
			for (int x = 0; x < e.w; x++)
				fwrite((const uint8 *)&seamless_canvas[(size_t)(e.y + y) * seamless_cw + e.x + x] + 1, 1, 3, f);
		result = fclose(f) == 0 ? 0 : -4;
		break;
	}
	seamless_shot_index = 0;					// First: the caller then knows it was taken
	seamless_shot_result = result;
}

// Per-window mode: update the host windows from the current frame
static void seamless_host_frame(bool have_dirty)
{
	if (!seamless_per_window || !host_surface || !drv)
		return;
	SeamlessPool pool;
	(void)pool;
	frame_stats::Timer stats_host(frame_stats::HOST_FRAME);
	SDL_Rect d = have_dirty ? sdl_update_video_rect : SDL_Rect{0, 0, 0, 0};
	// The host windows show the main display through the guest's gamma ramp
	// too: applied by HostFrame() when it reads the frame itself, and with
	// a canvas as the main display is copied into it
	const bool ramp = gamma_lut_on();
	seamless::HostFrameRamp(ramp && seamless_canvas.empty() ? &gamma_lut[0][0] : NULL);
	if (seamless_canvas.empty()) {
		seamless::HostFrame((const uint8 *)host_surface->pixels, host_surface->pitch, host_surface->w, host_surface->h,
			host_surface == guest_surface, d.x, d.y, d.w, d.h, seamless_px, seamless_py,
			seamless_layout.x, seamless_layout.y + seamless_top);
		return;
	}

	// Bring the canvas up to date. The other displays first: their frames
	// are compared with it row by row. SheepRazor: less often while they
	// stay the same, but always when the canvas has just been laid out, or
	// the guest has set the colours of one at 1 to 8 bits: a fade on it is
	// known without a compare, and starts at once.
	const int cw = seamless_cw;
	SDL_Rect changed[4];
	static QuietCompare quiet;
	extern uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal);
	bool colours = false;
	for (size_t i = 0; i < seamless_extras.size(); i++) {
		const SeamlessExtra &e = seamless_extras[i];
		int row_bytes;
		if (e.depth_mode <= APPLE_8_BIT && VideoExtraColours(e.index, row_bytes, NULL) != seamless_shadow[e.index].pal_gen)
			colours = true;
	}
	const bool compare = quiet.due() || seamless_canvas_stale || colours;
	// SheepRazor: this compare runs on the emulation thread, 60 times a
	// second while the host has input or anything on these displays
	// changes: 1.3 ms each for one display of 1512x949. A display that
	// has not changed for a second, and does not have the host pointer on
	// it, is compared every fourth time only, as often as when all is
	// quiet. SS_EXTRA_COLD=1 compares every time, as before; N every Nth.
	static int cold_every = -1;
	if (cold_every < 0) {
		const char *env = getenv("SS_EXTRA_COLD");
		cold_every = env ? atoi(env) : 4;
		if (cold_every < 1 || cold_every > 16)
			cold_every = 4;
	}
	static uint32 pass = 0, changed_at[4] = {0, 0, 0, 0};
	const bool every = seamless_canvas_stale || colours || quiet.slow();
	if (compare && ++pass == 0) {
		memset(changed_at, 0, sizeof(changed_at));
		pass = 1;
	}
	bool extras_changed = false;
	for (size_t i = 0; i < seamless_extras.size(); i++) {
		changed[i] = SDL_Rect{0, 0, 0, 0};
		if (!compare)
			continue;
		const SeamlessExtra &e = seamless_extras[i];
		const bool hot = i < 4 && changed_at[i] && pass - changed_at[i] <= 60;
		const bool pointer = seamless_px >= e.x && seamless_px < e.x + e.w && seamless_py >= e.y && seamless_py < e.y + e.h;
		if (!every && !hot && !pointer && pass % (uint32)cold_every != 0)
			continue;
		const uint8 *src = Mac2HostAddr(e.base);
		int x0 = e.w, x1 = -1, y0 = e.h, y1 = -1;
		if (e.depth_mode != APPLE_32_BIT)
			seamless_convert_extra(e, src, x0, x1, y0, y1);
		else for (int y = 0; y < e.h; y++, src += e.row_bytes) {
			uint32 *dst = &seamless_canvas[(size_t)(e.y + y) * cw + e.x];
			if (memcmp(dst, src, (size_t)e.w * 4) == 0)
				continue;
			const uint32 *sp = (const uint32 *)src;
			int l = 0, r = e.w - 1;
			while (dst[l] == sp[l]) l++;
			while (dst[r] == sp[r]) r--;
			memcpy(dst + l, sp + l, (size_t)(r - l + 1) * 4);
			if (l < x0) x0 = l;
			if (r > x1) x1 = r;
			if (y < y0) y0 = y;
			y1 = y;
		}
		if (y1 >= 0) {
			changed[i] = SDL_Rect{e.x + x0, e.y + y0, x1 - x0 + 1, y1 - y0 + 1};
			SDL_GetRectUnion(&seamless_canvas_changed, &changed[i], &seamless_canvas_changed);
			extras_changed = true;
			if (i < 4)
				changed_at[i] = pass;
		}
	}
	if (compare)
		quiet.result(extras_changed);
	seamless_canvas_shot_take();
	// The main display: what the host surface is known to have new
	// (not while it is changing size: the canvas is laid out again at the next tick)
	if (host_surface->w != seamless_cmw || host_surface->h != seamless_cmh)
		return;
	if (seamless_canvas_stale) {
		seamless_canvas_stale = false;
		d = SDL_Rect{0, 0, host_surface->w, host_surface->h};
	}
	const bool raw = host_surface == guest_surface;
	for (int y = d.y; y < d.y + d.h; y++) {
		const uint32 *src = (const uint32 *)((const uint8 *)host_surface->pixels + (size_t)y * host_surface->pitch) + d.x;
		uint32 *dst = &seamless_canvas[(size_t)(seamless_my + y) * cw + seamless_mx + d.x];
		if (ramp) {							// The canvas holds x, R, G, B bytes
			for (int x = 0; x < d.w; x++) {
				const uint32 v = raw ? __builtin_bswap32(src[x]) : src[x];
				uint8 *c = (uint8 *)(dst + x);
				c[0] = 0;
				c[1] = gamma_lut[0][(v >> 16) & 0xff];
				c[2] = gamma_lut[1][(v >> 8) & 0xff];
				c[3] = gamma_lut[2][v & 0xff];
			}
		} else if (raw)
			memcpy(dst, src, (size_t)d.w * 4);
		else
			for (int x = 0; x < d.w; x++)
				dst[x] = __builtin_bswap32(src[x]);
	}
	if (d.w > 0 && d.h > 0) {
		const SDL_Rect on_canvas = {d.x + seamless_mx, d.y + seamless_my, d.w, d.h};
		SDL_GetRectUnion(&seamless_canvas_changed, &on_canvas, &seamless_canvas_changed);
	}
	const uint8 *pixels = (const uint8 *)&seamless_canvas[0];
	seamless::HostFrame(pixels, cw * 4, cw, seamless_ch, true, d.w ? d.x + seamless_mx : 0, d.w ? d.y + seamless_my : 0, d.w, d.h,
		seamless_px, seamless_py, 0, 0);
	const bool only = seamless::host_pixels_only;
	seamless::host_pixels_only = true;
	for (size_t i = 0; i < seamless_extras.size(); i++)
		if (changed[i].w > 0)
			seamless::HostFrame(pixels, cw * 4, cw, seamless_ch, true, changed[i].x, changed[i].y, changed[i].w, changed[i].h,
				seamless_px, seamless_py, 0, 0);
	seamless::host_pixels_only = only;
}

// Is the host pointer on a display other than the main one? If so, where
// on the canvas.
static bool seamless_pointer_extra(float gx, float gy, int &x, int &y)
{
	for (size_t i = 0; i < seamless_extras.size(); i++) {
		const SeamlessExtra &e = seamless_extras[i];
		if (gx >= e.host_x && gx < e.host_x + e.w && gy >= e.host_y - e.host_top && gy < e.host_y + e.h) {
			x = e.x + (int)(gx - e.host_x);
			y = e.y + (gy < e.host_y ? 0 : (int)(gy - e.host_y));
			return true;
		}
	}
	return false;
}

// The host display that goes with the guest's display 'index' (1..3): the
// host's displays other than the primary one, in the order the host lists
// them. 'top' is the rows the host menu bar takes there.
static bool seamless_host_display(int index, SDL_Rect &r, int &top)
{
	if (index < 1 || index > 3)
		return false;
	if (seamless_fake_extra[index].on == 2)
		return false;
	if (seamless_fake_extra[index].on) {
		const SeamlessFakeDisplay &f = seamless_fake_extra[index];
		r = SDL_Rect{f.x, f.y, f.w, f.h};
		top = f.top;
		return true;
	}
	if (seamless_fake_on)
		return false;				// A test layout: only what the test gives
	int n = 0, k = 0;
	bool found = false;
	SDL_DisplayID *ids = SDL_GetDisplays(&n);
	const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
	for (int i = 0; ids && i < n && !found; i++) {
		if (ids[i] == primary || ++k != index)
			continue;
		found = SDL_GetDisplayBounds(ids[i], &r) && r.w >= 320 && r.h >= 240;
	}
	SDL_free(ids);
	top = 0;
#ifdef SDL_PLATFORM_MACOS
	extern int seamless_host_menubar_height_at(int x, int y);
	if (found)
		top = seamless_host_menubar_height_at(r.x + r.w / 2, r.y + r.h / 2);
#endif
	return found;
}

void seamless_set_fake_extra(int index, int on, int x, int y, int w, int h, int top)
{
	if (index < 1 || index > 3)
		return;
	const SeamlessFakeDisplay f = { on, x, y, w, h, top };
	seamless_fake_extra[index] = f;
}

// Once a tick: which of the guest's displays are shown, where the guest
// has them and where they are on the host. Lays out the canvas to match.
// Also keeps the guest's displays after the first in step with the host's:
// their size, whether they are there at all, and where they are relative
// to the main one.
static void seamless_update_displays(void)
{
	extern int VideoExtraCount(void);
	extern uint32 VideoExtraBase(int index, int &w, int &h, int &depth_mode, int &refnum);
	extern void VideoExtraSize(int index, int w, int h);
	extern uint32 VideoExtraColours(int index, int &row_bytes, rgb_color *pal);
	const VIDEO_MODE &mode = drv->mode;
	const int mw = VIDEO_MODE_X, mh = VIDEO_MODE_Y;
	std::vector<SeamlessExtra> ex;
	int main_l = 0, main_t = 0;
	const int count = seamless_per_window ? VideoExtraCount() : 0;
	if (count > 0) {
		std::vector<seamless::GuestDisplay> gd;
		if (!seamless::ReadGuestDisplays(gd))
			return;						// Keep what there was
		static int asked_w[4], asked_h[4], asked_age[4], off[4], moved_x[4], moved_y[4], moved_set[4];
		static int move_wait = 0;
		if (move_wait > 0)
			move_wait--;
		const bool hooks = seamless::GuestHookAlive();
		// A guest that has started again has its displays on, and where it
		// puts them itself: what was asked of the last one counts no more
		static uint32 resets = 0;
		if (resets != seamless::ResetCount()) {
			resets = seamless::ResetCount();
			for (int i = 0; i < 4; i++)
				off[i] = moved_set[i] = 0;
		}
		for (int i = 1; i <= 3; i++) {
			int w = 0, h = 0, depth = 0, refnum = 0;
			const uint32 base = VideoExtraBase(i, w, h, depth, refnum);
			if (!base)
				continue;
			SDL_Rect hr;
			int top = 0;
			const bool have_host = seamless_host_display(i, hr, top);
			// While desktop mode lasts, the host gives another display's menu
			// bar as a row shorter (32 rows for 33 on a built-in display with a
			// notch) and puts it back on the way out: the guest's display would
			// be resized and moved twice for each Ctrl-F2. The height it had
			// before desktop mode holds until desktop mode is over.
			static int kept_top[4] = { -1, -1, -1, -1 };
			if (seamless::space_mode && kept_top[i] >= 0)
				top = kept_top[i];
			else if (have_host)
				kept_top[i] = top;
			// Is it there on the host? If not, the guest's Display Manager
			// is asked to switch it off (which moves the windows on it to
			// another display), and on again when a host display comes.
			if (hooks && move_wait == 0 && seamless::DisplayCallResult() != 1 && have_host == (off[i] != 0)) {
				off[i] = !have_host;
				move_wait = 120;
				moved_set[i] = 0;
				seamless::RequestDisplayCall(have_host ? 3 : 2, refnum, 0, 0);
				seamless::DebugLog("display %d: %s", i + 1, have_host ? "there is a host display for it again: asked to switch it on" : "no host display for it: asked to switch it off");
			}
			if (!have_host)
				continue;
			// Its size
			const int want_w = hr.w, want_h = hr.h - top;
			if (asked_age[i] > 0)
				asked_age[i]--;
			if ((w != want_w || h != want_h) && (asked_w[i] != want_w || asked_h[i] != want_h || asked_age[i] == 0)) {
				asked_w[i] = want_w; asked_h[i] = want_h; asked_age[i] = 600;
				VideoExtraSize(i, want_w, want_h);
				seamless::DebugLog("display %d: host display at %d,%d %dx%d with %d rows of menu bar; guest display to be %dx%d (is %dx%d)",
					i + 1, hr.x, hr.y, hr.w, hr.h, top, want_w, want_h, w, h);
			}
			// Where the guest has it
			const seamless::GuestDisplay *g = NULL;
			for (size_t k = 0; k < gd.size(); k++) {
				if (gd[k].refnum == refnum)
					g = &gd[k];
				else if (gd[k].main) {
					main_l = gd[k].left; main_t = gd[k].top;
				}
			}
			// The guest's view of it at the driver's depth and row length,
			// as the frame is read: during a change of depth the two differ
			int row_bytes = 0;
			VideoExtraColours(i, row_bytes, NULL);
			if (!g || !g->active || g->base != base || depth < APPLE_1_BIT || depth > APPLE_32_BIT
			 || g->depth != 1 << (depth - APPLE_1_BIT) || g->row_bytes != row_bytes
			 || g->right - g->left != w || g->bottom - g->top != h || w != want_w || h != want_h)
				continue;				// Not there, or not as it will be
			// Where it should be: as the host's displays lie to each other
			const int tx = hr.x - seamless_layout.x, ty = hr.y + top - (seamless_layout.y + seamless_top);
			// (Not in program mode: the guest's arrangement around a main
			// display at a program's size is its own)
			if (hooks && move_wait == 0 && !seamless_program && seamless::DisplayCallResult() != 1 && (g->left != tx || g->top != ty)
			 && (!moved_set[i] || moved_x[i] != tx || moved_y[i] != ty)) {
				moved_set[i] = 1; moved_x[i] = tx; moved_y[i] = ty;
				move_wait = 120;
				seamless::RequestDisplayCall(1, refnum, tx, ty);
				seamless::DebugLog("display %d: the guest has it at %d,%d; asked to move it to %d,%d", i + 1, g->left, g->top, tx, ty);
			}
			const SeamlessExtra e = { i, g->left, g->top, w, h, base, hr.x, hr.y + top, top, depth, row_bytes };
			ex.push_back(e);
		}
	}

	// The canvas: the box round the main display (at 0,0 in the guest) and the others
	int x0 = 0, y0 = 0, x1 = mw, y1 = mh;
	for (size_t i = 0; i < ex.size(); i++) {
		x0 = std::min(x0, ex[i].x); y0 = std::min(y0, ex[i].y);
		x1 = std::max(x1, ex[i].x + ex[i].w); y1 = std::max(y1, ex[i].y + ex[i].h);
	}
	(void)main_l; (void)main_t;
	std::vector<seamless::Display> ds;
	const seamless::Display md = { -x0, -y0, mw, mh, seamless_layout.x, seamless_layout.y + seamless_top };
	ds.push_back(md);
	for (size_t i = 0; i < ex.size(); i++) {
		ex[i].x -= x0; ex[i].y -= y0;
		const seamless::Display d = { ex[i].x, ex[i].y, ex[i].w, ex[i].h, ex[i].host_x, ex[i].host_y };
		ds.push_back(d);
	}
	bool same = ex.size() == seamless_extras.size() && seamless_mx == -x0 && seamless_my == -y0 && seamless_cmw == mw && seamless_cmh == mh
		&& (ex.empty() ? seamless_canvas.empty() : (seamless_cw == x1 - x0 && seamless_ch == y1 - y0));
	for (size_t i = 0; same && i < ex.size(); i++)
		same = memcmp(&ex[i], &seamless_extras[i], sizeof(SeamlessExtra)) == 0;
	seamless::SetDisplays(ds, x0, y0);
	if (same)
		return;
	seamless_extras = ex;
	seamless_canvas_layouts++;					// The others' shadows count no more
	seamless_mx = -x0; seamless_my = -y0;
	seamless_cmw = mw; seamless_cmh = mh;
	if (ex.empty()) {
		seamless_cw = seamless_ch = 0;
		std::vector<uint32>().swap(seamless_canvas);
		seamless::DebugLog("displays: one");
	} else {
		seamless_cw = x1 - x0; seamless_ch = y1 - y0;
		seamless_canvas.assign((size_t)seamless_cw * seamless_ch, 0);
		seamless_canvas_changed = SDL_Rect{0, 0, seamless_cw, seamless_ch};
		seamless_canvas_stale = true;
		seamless::DebugLog("displays: %d, canvas %dx%d, main display at %d,%d on it", (int)ex.size() + 1, seamless_cw, seamless_ch, seamless_mx, seamless_my);
		for (size_t i = 0; i < ex.size(); i++)
			seamless::DebugLog("  display %d: %dx%d at %d,%d on the canvas, on the host at %d,%d; depth mode %02x, %d bytes a row", ex[i].index + 1, ex[i].w, ex[i].h, ex[i].x, ex[i].y, ex[i].host_x, ex[i].host_y, ex[i].depth_mode, ex[i].row_bytes);
	}
	update_sdl_video(NULL, 0, 0, mw, mh);		// The overlay's mask is laid out anew
}

// Program mode: where the guest screen is shown in the overlay, in points
// from its top left, as SDL letterboxes it
static seamless::FitRect seamless_program_fit(void)
{
	const VIDEO_MODE &mode = drv->mode;
	int ww = 0, wh = 0;
	SDL_GetWindowSize(sdl_window, &ww, &wh);
	return seamless::FitScreen(ww, wh, SDL_GetWindowPixelDensity(sdl_window), VIDEO_MODE_X, VIDEO_MODE_Y,
		PrefsFindBool("scale_integer"));
}

// Program mode: the guest screen pixel under a point on the host
// (global coordinates), the letterbox clamped to the screen's edges
static void seamless_program_point(float gx, float gy, int &x, int &y)
{
	const VIDEO_MODE &mode = drv->mode;
	int wx = 0, wy = 0;
	SDL_GetWindowPosition(sdl_window, &wx, &wy);
	seamless::FitToGuest(seamless_program_fit(), VIDEO_MODE_X, VIDEO_MODE_Y, gx - wx, gy - wy, x, y);
}

// Program mode: keep the host pointer over the guest screen, not in the
// bands of the letterbox around it, while the overlay has the keyboard
// focus (SDL applies the rect then only) and the mouse is not grabbed (a
// grab holds the pointer still anyway). Emulation thread, once a tick.
static void seamless_confine_pointer(bool on)
{
	if (!sdl_window)
		return;
	SDL_Rect r = { 0, 0, 0, 0 };
	if (on) {
		const seamless::FitRect f = seamless_program_fit();
		r.x = (int)ceilf(f.x);
		r.y = (int)ceilf(f.y);
		r.w = std::max((int)floorf(f.x + f.w) - r.x, 1);
		r.h = std::max((int)floorf(f.y + f.h) - r.y, 1);
	}
	if (on == seamless_confined && (!on || (r.x == seamless_confined_rect.x && r.y == seamless_confined_rect.y
	 && r.w == seamless_confined_rect.w && r.h == seamless_confined_rect.h)))
		return;
	seamless_confined = on;
	seamless_confined_rect = r;
	SDL_SetWindowMouseRect(sdl_window, on ? &r : NULL);
	if (on)
		seamless::DebugLog("mouse: kept to the guest screen at %d,%d %dx%d points", r.x, r.y, r.w, r.h);
	else
		seamless::DebugLog("mouse: no longer kept to the guest screen");
}

// Seamless mode, not program mode: the main display's guest pixel under a
// point on the host (global coordinates), through the overlay as SDL shows
// it: the rows above the guest screen and any scaling, with its bands
// (desktop mode's Space can be smaller than the overlay, see
// seamless_rows()). Not clamped; the rows above the guest screen count as
// its first row.
static void seamless_overlay_point(float gx, float gy, int &x, int &y)
{
	const VIDEO_MODE &mode = drv->mode;
	int wx = 0, wy = 0, ww = 0, wh = 0;
	SDL_GetWindowPosition(sdl_window, &wx, &wy);
	SDL_GetWindowSize(sdl_window, &ww, &wh);
	seamless::OverlayToGuest(ww, wh, SDL_GetWindowPixelDensity(sdl_window), VIDEO_MODE_X, VIDEO_MODE_Y,
		seamless_rows(VIDEO_MODE_Y), PrefsFindBool("scale_integer"), gx - wx, gy - wy, x, y);
}

// Tell the guest where the host pointer is. Seamless mode does not use
// window-relative motion events: there are many windows, and a window gets
// no motion events while it lets the mouse through.
static void seamless_feed_pointer(void)
{
	if (!sdl_window || !drv || mouse_grabbed || TestCtlHoldsPointer())
		return;
	float gx, gy;
	SDL_GetGlobalMouseState(&gx, &gy);
	if (seamless_program) {
		int px, py;
		seamless_program_point(gx, gy, px, py);
		drv->mouse_moved(px, py);
		return;
	}
	int ex, ey;
	if (seamless_pointer_extra(gx, gy, ex, ey)) {
		drv->mouse_moved(ex + seamless::OriginX(), ey + seamless::OriginY());
		return;
	}
	int x, y;
	seamless_overlay_point(gx, gy, x, y);
	drv->mouse_moved(x, y);
}

// Is the host pointer over something the guest shows (a window, the menu
// bar, an open menu), or is the guest in the middle of a drag? If not, a
// click there is not the guest's, even if a host window of ours received it.
static bool seamless_pointer_on_guest(void)
{
	if (!sdl_window || !drv || mouse_grabbed || seamless_program)
		return true;
	if (seamless::GuestButtonDown() || seamless::MenuOpen())
		return true;
	float gx, gy;
	SDL_GetGlobalMouseState(&gx, &gy);
	int ex, ey;
	if (seamless_pointer_extra(gx, gy, ex, ey))
		return seamless::OpaqueAt(ex, ey) || seamless::HitAt(ex, ey);
	int x, y;
	seamless_overlay_point(gx, gy, x, y);
	return seamless::OpaqueAt(x + seamless_mx, y + seamless_my) || seamless::HitAt(x + seamless_mx, y + seamless_my);
}

// The layout the host calls for now: the primary display, less the rows
// the host menu bar is taller than the guest's.
static bool seamless_read_layout(SeamlessLayout &l)
{
	if (seamless_fake_on) {
		l = seamless_fake;
		return true;
	}
	SDL_Rect r = { 0, 0, 0, 0 };
	const SDL_DisplayID id = SDL_GetPrimaryDisplay();
#ifdef SDL_PLATFORM_WINDOWS
	// The work area: the guest screen leaves the taskbar alone
	if (!id || !SDL_GetDisplayUsableBounds(id, &r) || r.w <= 0 || r.h <= 0)
		return false;
#else
	if (!id || !SDL_GetDisplayBounds(id, &r) || r.w <= 0 || r.h <= 0)
		return false;
#endif
	l.x = r.x;
	l.y = r.y;
	l.top = 0;
	l.h = r.h;
#ifdef SDL_PLATFORM_MACOS
	// The host keeps ordinary windows below its menu bar, which is taller
	// than the guest's. The guest screen starts far enough down that both
	// menu bars end on the same row, and goes on to the display's bottom.
	l.top = seamless::LayoutRows(r.h, seamless_host_menubar_height(), SEAMLESS_GUEST_MBAR, l.h);
#endif
	l.w = r.w;
	const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(id);
	l.fast = dm && dm->refresh_rate >= 100.0f;
	return l.h >= 240 && l.w >= 320;
}

// For testctl: pretend the display is this one (w, h the whole display), or stop pretending
void SeamlessFakeLayout(bool on, int x, int y, int w, int h, int top)
{
	seamless_fake.x = x;
	seamless_fake.y = y;
	seamless_fake.top = top;
	seamless_fake.w = w;
	seamless_fake.h = h - top;
	seamless_fake.fast = seamless_layout.fast;
	seamless_fake_on = on;
	seamless_displays_changed = true;
}

// Once per tick: when the display the guest screen is on has changed (its
// size, its place among the displays, its menu bar), follow it. A size the
// guest is not at is asked of the guest, and the layout is taken into use
// when the guest has switched (see init_sdl_video()); anything else is
// taken into use at once. In desktop mode's Space (space_w x space_h, the
// overlay's size there; 0 out of it) the guest screen follows the Space
// instead (seamless::SpaceLayout()); the overlay is left where the Space
// has it, and display events wait until it is out.
static void seamless_follow_display(int space_w, int space_h)
{
	const bool space = space_w > 0 && space_h > 0;
	extern void VideoDisplaySize(int w, int h);
	static int wait = 30, stable = 0, again = 0;
	static bool replace = false;
	static SeamlessLayout seen = { 0, 0, 0, 0, 0, false };

	// Program mode: the guest's size is a program's, not the display's.
	// What changed is followed once it is over (the flag stays set)
	if (seamless_program)
		return;
	if (seamless_displays_changed && !space) {
		seamless_displays_changed = false;
		replace = true;				// The host may have moved our windows
		wait = 0;
		again = 90;					// ... and may move them some more: once again when it has gone quiet
		int ox = 0, oy = 0, ow = 0, oh = 0;
		SDL_GetWindowPosition(sdl_window, &ox, &oy);
		SDL_GetWindowSize(sdl_window, &ow, &oh);
		seamless::DebugLog("overlay at %d,%d %dx%d, belongs at %d,%d %dx%d", ox, oy, ow, oh,
			seamless_layout.x, seamless_layout.y, seamless_layout.w, seamless_layout.h + seamless_layout.top);
	}
	if (again > 0 && !space && --again == 0) {
		seamless::HostReplaceAll();
		seamless_shape_reset = true;
	}
	if (seamless_next_valid && ++seamless_next_age > 600) {
		seamless::DebugLog("layout: the guest did not switch to %dx%d; asking again", seamless_next.w, seamless_next.h);
		seamless_next_valid = false;
	}
	if (--wait > 0)
		return;
	wait = 30;

	// In the Space, the layout in use, made to fit it: the display is not
	// read again there, where the host's menu bar is hidden and what is read
	// of it may differ (it would switch the guest on any display)
	SeamlessLayout l;
	if (space) {
		l = seamless_layout;
		l.top = seamless::SpaceLayout(space_w, space_h, l.top, l.w, l.h);
	} else if (!seamless_read_layout(l))
		return;
	if (seamless_next_valid && l.same(seamless_next))
		return;						// Already asked of the guest
	if (l.same(seamless_layout)) {
		stable = 0;
		if (replace && !space) {
			replace = false;
			seamless::HostReplaceAll();
			seamless_shape_reset = true;
			seamless::DebugLog("layout unchanged after a display event; host windows placed again");
		}
		return;
	}

	// Display changes come in bursts: wait until two looks in a row agree
	wait = 12;
	if (!l.same(seen)) {
		seen = l;
		stable = 0;
		return;
	}
	if (++stable < 2)
		return;
	stable = 0;
	if (!space)
		replace = false;

	const VIDEO_MODE &mode = drv->mode;
	seamless::DebugLog("layout: %s at %d,%d, guest screen to be %dx%d with %d rows above it (was %d,%d %dx%d, %d)",
		space ? "desktop mode's Space" : "display now", l.x, l.y, l.w, l.h, l.top,
		seamless_layout.x, seamless_layout.y, VIDEO_MODE_X, VIDEO_MODE_Y, seamless_layout.top);
	if (l.w != VIDEO_MODE_X || l.h != VIDEO_MODE_Y) {
		seamless_next = l;
		seamless_next_valid = true;
		seamless_next_age = 0;
		VideoDisplaySize(l.w, l.h);
		return;
	}

	// Same guest screen, somewhere else
	const bool resize = l.top != seamless_layout.top;
	seamless_layout = l;
	seamless_top = l.top;
	seamless_fast_refresh = l.fast;
	if (resize && !space) {
		SDL_SetWindowSize(sdl_window, l.w, l.h + l.top);
		SDL_SetRenderLogicalPresentation(sdl_renderer, l.w, l.h + l.top,
			PrefsFindBool("scale_integer") ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE : SDL_LOGICAL_PRESENTATION_LETTERBOX);
	}
	seamless_shape_reset = true;
	seamless::HostReplaceAll();
	update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
}

// Once per VBL, on the emulation thread: refresh the window mask, queue a
// redraw of what changed, and let clicks through where the guest shows nothing.
#ifdef SDL_PLATFORM_MACOS
// The overlay takes the keyboard from a host window about to be hidden
// (seamless_host.cpp): in desktop mode it is the window that has the guest
// screen, and the host then brings its Space back when the application is
// switched to again, not the Space of a window hidden now
void VideoOverlayMakeKey(void)
{
	extern void seamless_window_make_key(SDL_Window *window);
	if (sdl_window)
		seamless_window_make_key(sdl_window);
}
#else
// No desktop mode on other hosts (seamless_host.cpp calls it all the same)
void VideoOverlayMakeKey(void) {}
#endif

static void seamless_tick(void)
{
	if (!sdl_window || !drv)
		return;
	SeamlessPool pool;
	(void)pool;
	// Desktop mode (hotkey-F2): the whole guest screen, in a full-screen
	// Space of its own. The overlay window is what goes there; while it is
	// there, or on its way in or out, it is not treated as the overlay.
	//   0 not in a Space, 1 entering or in it, 2 leaving it
	static int space_state = 0, space_ticks = 0;
	static bool space_seen = false;
	static bool program_was = false, program_parked = false;	// Program mode as last seen, and parked (below)
	static int redraw_again = 0;			// Ticks to a second full redraw of the overlay
#ifdef SDL_PLATFORM_MACOS
	if (seamless_per_window) {
		extern int seamless_window_state(SDL_Window *window);
		extern void seamless_overlay_prepare_space(SDL_Window *window);
		extern void seamless_overlay_toggle_space(SDL_Window *window);
		extern void seamless_overlay_restore(SDL_Window *window);
		extern void seamless_overlay_describe(SDL_Window *window, char *buf, size_t size);
		static int describe_in = 0;			// Ticks to a second look at the overlay after coming back
		const bool in_space = (seamless_window_state(sdl_window) & 8) != 0;
		// A program that takes the whole screen, such as a full-screen
		// game, hides the guest's menu bar: desktop mode for as long as it
		// is hidden (see AutoDesktop). (The guest also sets its height to
		// 0 while a contextual menu is open.) The height read is the
		// current process's, and background processes get short turns:
		// AutoDesktop leaves out short runs. The test switch stands in
		// for the application being active, and keeps the Space away.
		{
			static bool pref_read = false;
			if (!pref_read) {
				pref_read = true;
				seamless::auto_desktop.Enable(PrefsFindBool("autodesktop"));
			}
			const bool hidden = seamless_mbar_up == seamless::ResetCount() + 1
				&& ReadMacInt16(0x0baa) == 0 && !seamless::MenuOpen();
			// (Not while program mode is parked, below: the user left its
			// Space, and it is not taken back there unasked)
			const bool settled = (space_state == 0 || (space_state == 1 && space_seen))
				&& (seamless_app_active() || seamless::debug_space) && !seamless::GuestButtonDown()
				&& !(seamless_program && program_parked);
			const bool was_owned = seamless::auto_desktop.Owned();
			const int turn = seamless::auto_desktop.Tick(hidden, seamless::ShowDesktop(), settled);
			if (turn < 0 && seamless_program) {
				// The guest's menu bar is back, but not the guest's size: desktop
				// mode stays on, and program mode turns it off when it is over
				seamless_program_desktop = true;
				seamless::DebugLog("desktop mode: kept on for program mode, though the guest's menu bar is back");
			} else if (turn) {
				seamless::DebugLog(turn > 0 ? "desktop mode: on, for a program that hides the guest's menu bar"
					: "desktop mode: off, the guest's menu bar is back");
				seamless::SetShowDesktop(turn > 0);
			} else if (was_owned && !seamless::auto_desktop.Owned())
				seamless::DebugLog("desktop mode: turned off by the user or the host; not on again until the guest's menu bar is back");
		}
		// Program mode (see seamless_program): desktop mode is turned on as it
		// starts, unless already on, and off as it ends if it was turned on
		// for it. Left by the user from the host side (or never reached), it
		// is "parked": the overlay shows the program on the desktop, and
		// hotkey-F2 takes it back into the Space; nothing else does.
		{
			const bool program = seamless_program;
			const bool shown = seamless::ShowDesktop();
			if (program && !program_was) {
				program_parked = false;
				seamless_program_desktop = !shown;
				if (!shown)
					seamless::SetShowDesktop(true);
				seamless::DebugLog(shown ? "desktop mode: already on as program mode starts" : "desktop mode: on, for program mode");
			} else if (program) {
				if (!shown && !program_parked) {
					program_parked = true;
					seamless::DebugLog("program mode: parked, desktop mode was left; hotkey-F2 goes back to it");
				} else if (shown && program_parked) {
					program_parked = false;
					seamless_program_desktop = true;
					seamless::DebugLog("program mode: desktop mode on again");
				}
			} else if (program_was) {
				if (seamless_program_desktop && shown && seamless::auto_desktop.Enabled() && seamless::auto_desktop.Hidden()) {
					// The program still hides the guest's menu bar, as a game
					// does for a moment as it quits (DrawSprocket puts it
					// back a quarter of a second after the switch): desktop
					// mode is left on and ends with the menu bar's return, as
					// for a program at the display's size, so that the Space
					// is not left and entered again
					seamless::auto_desktop.Adopt();
					seamless::DebugLog("desktop mode: kept on after program mode, until the guest's menu bar is back");
				} else if (seamless_program_desktop && shown) {
					seamless::SetShowDesktop(false);
					seamless::DebugLog("desktop mode: off, program mode is over");
				}
				seamless_program_desktop = false;
				program_parked = false;
			}
			program_was = program;
		}
		const bool want_space = seamless::ShowDesktop();
		// Out of the Space: through SDL if SDL has the window full-screen
		// (it would otherwise take it back there), else as the window's own
		// button does
		auto leave = []() {
			if (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN)
				SDL_SetWindowFullscreen(sdl_window, false);
			else
				seamless_overlay_toggle_space(sdl_window);
		};
		if (space_state == 0 && in_space) {
			// Full-screen without desktop mode (a direct toggle that came
			// late, or something else): not where the overlay belongs
			char desc[256];
			seamless_overlay_describe(sdl_window, desc, sizeof(desc));
			seamless::DebugLog("desktop mode: the overlay is in a full-screen Space without desktop mode (%s); taking it out", desc);
			seamless_overlay_prepare_space(sdl_window);	// Until it is out: not above the host menu bar
			seamless::SetShowDesktop(false);
			leave();
			space_state = 2;
			space_ticks = 0;
		} else if (space_state == 0 && want_space && seamless_app_active() && !seamless::debug_space) {
			seamless::DebugLog("desktop mode: entering a full-screen Space");
			seamless_overlay_prepare_space(sdl_window);
			SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_MENU_VISIBILITY, "0");	// The guest has a menu bar of its own
			SDL_SetWindowFullscreen(sdl_window, true);
			space_state = 1;
			space_ticks = 0;
			space_seen = false;
		} else if (space_state == 1) {
			space_ticks++;
			if (in_space && !space_seen) {
				space_seen = true;
				seamless_shape_reset = true;
				char desc[256];
				seamless_overlay_describe(sdl_window, desc, sizeof(desc));
				seamless::DebugLog("desktop mode: in the Space after %d ticks; overlay: %s", space_ticks, desc);
			}
			if (!space_seen && space_ticks == 120) {
				// SDL did something else (a window covering the screen); ask the window itself
				seamless::DebugLog("desktop mode: not in a Space yet, toggling the window directly");
				SDL_SetWindowFullscreen(sdl_window, false);
				seamless_overlay_toggle_space(sdl_window);
			}
			if (!want_space || (space_seen && !in_space) || (!space_seen && space_ticks > 400)) {
				// Asked to leave, left by the user from the host side, or never got there
				seamless::DebugLog("desktop mode: leaving the Space (%s)", !want_space ? "asked to" : space_seen ? "the window left it" : "it was never entered");
				seamless::SetShowDesktop(false);
				if (in_space)
					leave();
				space_state = 2;
				space_ticks = 0;
			}
		} else if (space_state == 2) {
			space_ticks++;
			if (in_space && space_ticks % 180 == 0) {
				// Still there: ask again, and again, for as long as it takes
				// (it used to be asked once; an overlay that stayed full-screen
				// kept desktop mode on with no way out)
				if (space_ticks <= 900) {
					char desc[256];
					seamless_overlay_describe(sdl_window, desc, sizeof(desc));
					seamless::DebugLog("desktop mode: still in the Space after %d ticks, asking again (%s)", space_ticks, desc);
				}
				if (space_ticks % 360 == 0)
					seamless_overlay_toggle_space(sdl_window);
				else
					leave();
			}
			// Back once the window has been out of it a while: the host's
			// animation back to the desktop takes about half a second, and
			// windows shown before it is over can end up in the Space
			if (!in_space && space_ticks > 45) {
				space_state = 0;
				seamless_overlay_restore(sdl_window);
				seamless_setup_overlay(sdl_window);
				char desc[256];
				seamless_overlay_describe(sdl_window, desc, sizeof(desc));
				seamless::DebugLog("desktop mode: back after %d ticks; overlay: %s; SDL full-screen flag %d", space_ticks, desc,
					(SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN) ? 1 : 0);
				// Where and how big it belongs (the host may have kept the
				// window below its menu bar, or at another size, on the way
				// out), and drawn anew in full: what was drawn on the way out
				// went to a window still changing
				int ow = 0, oh = 0;
				SDL_GetWindowSize(sdl_window, &ow, &oh);
				if (ow != seamless_layout.w || oh != seamless_layout.h + seamless_top) {
					seamless::DebugLog("desktop mode: overlay is %dx%d, belongs %dx%d", ow, oh, seamless_layout.w, seamless_layout.h + seamless_top);
					SDL_SetWindowSize(sdl_window, seamless_layout.w, seamless_layout.h + seamless_top);
				}
				SDL_SetWindowPosition(sdl_window, seamless_layout.x, seamless_layout.y);
				seamless_shape_reset = true;
				const VIDEO_MODE &mode = drv->mode;
				update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
				redraw_again = 15;
				seamless::HostReplaceAll();
				describe_in = 60;
			}
		}
		if (describe_in > 0 && --describe_in == 0) {
			char desc[256];
			seamless_overlay_describe(sdl_window, desc, sizeof(desc));
			seamless::DebugLog("desktop mode: a second after coming back, overlay: %s; app %s", desc, seamless_app_active() ? "active" : "inactive");
		}
		seamless::space_mode = space_state != 0;
		seamless_space_reached = space_state == 1 && space_seen;
	}
#endif
	if (space_state != 0)
		;
	else if (seamless_per_window)
		seamless_setup_overlay(sdl_window);
	else
		make_window_transparent(sdl_window);
	{
		// What the guest screen's size follows: the display, or desktop
		// mode's Space while the user has desktop mode on; neither while a
		// program has set its own resolution or has the whole screen
		// (seamless::LayoutFollows())
		const int space = space_state == 0 ? 0 : space_state == 1 && space_seen ? 1 : 2;
		const bool by_user = !seamless::auto_desktop.Owned() && !seamless_program_desktop
			&& !seamless::auto_desktop.ProgramHasScreen();
		const seamless::Follow follow = seamless::LayoutFollows(space, by_user, seamless_program);
		if (follow == seamless::FOLLOW_DISPLAY)
			seamless_follow_display(0, 0);
		else if (follow == seamless::FOLLOW_SPACE) {
			int sw = 0, sh = 0;
			if (SDL_GetWindowSize(sdl_window, &sw, &sh) && sw > 0 && sh > 0)
				seamless_follow_display(sw, sh);
		}
	}
	if (space_state == 0) {
		int ox, oy;
		SDL_GetWindowPosition(sdl_window, &ox, &oy);
		if (ox != seamless_layout.x || oy != seamless_layout.y)
			SDL_SetWindowPosition(sdl_window, seamless_layout.x, seamless_layout.y);
	}

	const VIDEO_MODE &mode = drv->mode;
	const bool depth32 = VIDEO_MODE_DEPTH == VIDEO_DEPTH_32BIT;
	{
		// The overlay changed size (into desktop mode's Space or out of it):
		// drawn anew in full, with the rows above the guest screen and the
		// scaling as it is now (see seamless_present_rows())
		static int last_w = -1, last_h = -1;
		int ow = 0, oh = 0;
		SDL_GetWindowSize(sdl_window, &ow, &oh);
		if (ow != last_w || oh != last_h) {
			last_w = ow;
			last_h = oh;
			update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
		}
	}
#if defined(SDL_PLATFORM_MACOS) || defined(SDL_PLATFORM_WINDOWS)
	// The overlay is hidden while another application is active, and what
	// was drawn to it meanwhile is lost. Redraw it all when it comes back.
	static bool was_active = false;
	const bool active = seamless_app_active();
	if (active && !was_active) {
		seamless_shape_reset = true;		// The window was hidden and is shown again
		update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
		// Once more a quarter of a second on: the menu bar was seen
		// missing after a switch back to the emulator, and the window may
		// not have been on screen yet when this first redraw was made
		redraw_again = 15;
		extern int seamless_window_state(SDL_Window *window);
		int ox = 0, oy = 0, ow = 0, oh = 0;
		SDL_GetWindowPosition(sdl_window, &ox, &oy);
		SDL_GetWindowSize(sdl_window, &ow, &oh);
		seamless::DebugLog("activated: overlay at %d,%d %dx%d, state %d, guest screen %dx%d, %d rows above it",
			ox, oy, ow, oh, seamless_window_state(sdl_window), VIDEO_MODE_X, VIDEO_MODE_Y, seamless_top);
	} else if (active && redraw_again > 0 && --redraw_again == 0) {
		seamless_shape_reset = true;
		update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
	} else if (seamless_shape_fill || seamless_shape_whole != seamless_shape_held())
		update_sdl_video(NULL, 0, 0, VIDEO_MODE_X, VIDEO_MODE_Y);
	was_active = active;
#endif
	// The host surface holds the frame at 32 bits per pixel whatever the
	// guest depth is (one frame behind for the lower depths).
	(void)depth32;
	const bool have32 = host_surface && host_surface->w == VIDEO_MODE_X && host_surface->h == VIDEO_MODE_Y;
	seamless_update_displays();
	seamless::Rect d;
	if (seamless_canvas.empty()) {
		// Where the frame may have changed since the last call. The rects
		// of the call before count once more: below millions of colours
		// their pixels reach the host surface only at the present that
		// follows this.
		static SDL_Rect before = {0,0,0,0};
		SDL_LockMutex(sdl_update_video_mutex);
		const SDL_Rect since = seamless_changed_rect;
		seamless_changed_rect.x = seamless_changed_rect.y = seamless_changed_rect.w = seamless_changed_rect.h = 0;
		SDL_UnlockMutex(sdl_update_video_mutex);
		SDL_Rect both;
		SDL_GetRectUnion(&before, &since, &both);
		before = since;
		const seamless::Rect changed = {both.x, both.y, both.w, both.h};
		d = seamless::Update(VIDEO_MODE_X, VIDEO_MODE_Y,
			have32 ? (const uint8 *)host_surface->pixels : NULL, have32 ? host_surface->pitch : 0, &changed);
	} else {
		// The canvas changes only where seamless_host_frame() writes it
		const seamless::Rect changed = {seamless_canvas_changed.x, seamless_canvas_changed.y, seamless_canvas_changed.w, seamless_canvas_changed.h};
		seamless_canvas_changed = SDL_Rect{0, 0, 0, 0};
		d = seamless::Update(seamless_cw, seamless_ch, (const uint8 *)&seamless_canvas[0], seamless_cw * 4, &changed);
		// Of that, what is on the main display
		const int x0 = std::max(d.x - seamless_mx, 0), y0 = std::max(d.y - seamless_my, 0);
		const int x1 = std::min(d.x + d.w - seamless_mx, (int)VIDEO_MODE_X), y1 = std::min(d.y + d.h - seamless_my, (int)VIDEO_MODE_Y);
		d.x = x0; d.y = y0;
		d.w = x1 > x0 && y1 > y0 ? x1 - x0 : 0;
		d.h = y1 - y0;
	}
	if (d.w > 0)
		update_sdl_video(NULL, d.x, d.y, d.w, d.h);

	float gx, gy;
	int wx, wy;
	SDL_GetGlobalMouseState(&gx, &gy);
	SDL_GetWindowPosition(sdl_window, &wx, &wy);
	const bool program = seamless_program;
	if (program) {
		// The guest screen, scaled to fit the overlay
		seamless_program_point(gx, gy, seamless_px, seamless_py);
		seamless_px += seamless_mx;
		seamless_py += seamless_my;
	} else {
		// Through the overlay as it is shown; the rows above the guest
		// screen belong to the guest menu bar
		seamless_overlay_point(gx, gy, seamless_px, seamless_py);
		wy += seamless_rows(VIDEO_MODE_Y);	// Where the guest screen starts (for testctl)
		// From here on they are canvas coordinates
		seamless_px += seamless_mx;
		seamless_py += seamless_my;
		(void)seamless_pointer_extra(gx, gy, seamless_px, seamless_py);
	}
	// The overlay takes the mouse over what it shows, during a drag, and
	// everywhere while a menu is open (a click elsewhere must close it).
	// In program mode it takes it everywhere.
	const bool opaque = program || seamless::GuestButtonDown() || seamless::MenuOpen() || seamless::OpaqueAt(seamless_px, seamless_py);
	{
		// Diagnostics: log every change of what decides where clicks go
		extern int seamless_window_state(SDL_Window *window);
		static int last = -1;
		const int st = seamless_window_state(sdl_window);
		const int now = (seamless_app_active() ? 1 : 0) | (st << 1) | (seamless::GuestButtonDown() ? 16 : 0)
			| (seamless::MenuOpen() ? 32 : 0) | (seamless::OpaqueAt(seamless_px, seamless_py) ? 64 : 0)
			| (seamless::HitAt(seamless_px, seamless_py) ? 128 : 0);
		if (now != last) {
			last = now;
			seamless::DebugLog("state: app %s, overlay %s%s%s, opaque %d (button %d menu %d mask %d), over guest window %d, pointer %d,%d",
				(now & 1) ? "active" : "inactive", (st & 1) ? "visible" : "hidden", (st & 2) ? " ignoring" : " TAKING-MOUSE", (st & 4) ? " key" : "",
				(int)opaque, (now >> 4) & 1, (now >> 5) & 1, (now >> 6) & 1, (now >> 7) & 1, seamless_px, seamless_py);
		}
		static bool overlay_hidden = false;
		if (seamless::debug_no_overlay != overlay_hidden) {
			overlay_hidden = seamless::debug_no_overlay;
			if (overlay_hidden) SDL_HideWindow(sdl_window); else SDL_ShowWindow(sdl_window);
			seamless::DebugLog("overlay %s by test switch", overlay_hidden ? "hidden" : "shown");
		}
	}
	seamless::TickInfo ti = { wx, wy, seamless_px, seamless_py, opaque };
	seamless::SetTickInfo(ti);

	// Feed the pointer position to the guest directly. The window gets no
	// motion events while it ignores the mouse, and the first one after it
	// stops ignoring can be lost.
	static int last_gx = -1, last_gy = -1;
	const bool moved = ti.guest_x != last_gx || ti.guest_y != last_gy;
	last_gx = ti.guest_x;
	last_gy = ti.guest_y;
	// (not from another Space, while the guest screen has one of its own)
	// (in program mode, only while we are the active application: the
	// pointer elsewhere would be pinned to the edge of the guest screen)
	if (moved && !mouse_grabbed && !TestCtlHoldsPointer() && (opaque || seamless::HitAt(seamless_px, seamless_py))
	 && ((space_state == 0 && !program) || seamless_app_active()))
		drv->mouse_moved(ti.guest_x + seamless::OriginX(), ti.guest_y + seamless::OriginY());

	// Applied on every tick (see HostClickThrough for why). While the mouse
	// is grabbed the overlay takes every press over the main display: the
	// hidden host pointer stands still, and a press let through there would
	// land in whatever is under it, perhaps another application.
	seamless::HostClickThrough(sdl_window, !opaque && !mouse_grabbed);
	seamless_relative_everywhere(mouse_grabbed);
	seamless_confine_pointer(program && !mouse_grabbed && seamless_app_active() && !seamless::debug_no_overlay
		&& SDL_GetKeyboardFocus() == sdl_window);
}
#endif

// The next step of a right-click on its way to the guest, once per VBL, in
// window mode and seamless mode alike.
static void right_click_tick(void)
{
	int step;
	{
		std::lock_guard<std::mutex> lock(right_click_lock);
		if (right_click_queue.empty())
			return;
		step = right_click_queue.front();
		right_click_queue.erase(right_click_queue.begin());
	}
	switch (step) {
	case 1: ADBKeyDown(0x36); break;	// Control
	case 2: ADBMouseDown(0); break;
	case 3: ADBMouseUp(0); break;
	case 4: if (!(SDL_GetModState() & SDL_KMOD_CTRL)) ADBKeyUp(0x36); break;
	}
}

// A host right button press or release. Mac OS 9 has one mouse button, and
// its contextual menus come up on Control-click, so with the prefs item
// "rightclick" the press is passed on as Control-click: the Control key goes
// down first, the button a tick later (see right_click_tick), so the guest
// sees the modifier when the button comes down. Without it, the button goes
// to the guest as ADB button 1, as before. testctl's rclick calls this too.
void VideoRightButton(bool down)
{
	std::lock_guard<std::mutex> lock(right_click_lock);
	if (!PrefsFindBool("rightclick")) {
		if (down) ADBMouseDown(1); else ADBMouseUp(1);
		return;
	}
	if (down) {
		// The key has to be down before the button goes down: they are
		// passed on a tick or two apart
		right_ctrl_held = true;
		right_click_queue.push_back(1);
		right_click_queue.push_back(0);
		right_click_queue.push_back(2);
	} else if (right_ctrl_held) {
		right_ctrl_held = false;
		right_click_queue.push_back(3);
		right_click_queue.push_back(0);
		right_click_queue.push_back(4);
	}
}

#ifdef ENABLE_SEAMLESS
// Called on the emulation thread whenever it handles an interrupt. If the
// redraw thread asked for it, put what changed on the host now: only
// pixels, none of what is done once per guest tick. Returns whether it
// had been asked to.
bool VideoHostPresentPending(void)
{
	if (!seamless_present_pending)
		return false;
	seamless_present_pending = false;
	if (seamless_mode && sdl_window && drv && SDL_GetCurrentThreadID() == sdl_renderer_thread_id) {
		seamless_present_only = true;
		seamless::host_pixels_only = true;
		present_sdl_video();
		seamless::host_pixels_only = false;
		seamless_present_only = false;
	}
	return true;
}
#endif

#ifdef SHEEPSHAVER
#include "opengl.h"

// SheepRazor: in window mode, while the guest draws, each VBL presents the
// whole frame as it is now, and the VBL after the last change presents it once
// more. A picture the guest draws just after the compare is otherwise first
// compared after the next VBL's present, and is often replaced before the VBL
// after that: such pictures are never shown. The repeat shows them one VBL
// late. Presenting the whole live frame, not the compare's rectangle, shows a
// picture that moved since the compare where it went. Millions, Thousands and
// 256 colours, without VOSF; a repeat does not arm another, so an idle screen
// costs nothing. SS_PRESENT_REPEAT=1 keeps the repeat alone, 0 neither.
static bool present_repeat_armed = false;			// The last VBL presented a change

static void present_repeat_check(void)
{
	static int mode = -1;		// 0 off; 1 the repeat; 2 the repeat and whole presents
	if (mode < 0) {
		const char *e = getenv("SS_PRESENT_REPEAT");
		mode = e && strcmp(e, "0") == 0 ? 0 : e && strcmp(e, "1") == 0 ? 1 : 2;
	}
	bool on = mode && display_type == DISPLAY_WINDOW && !use_vosf && drv && guest_surface && the_buffer;
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		on = false;
#endif
	bool convert = false;		// Thousands: guest_surface is a copy, made from the frame here
	if (on && guest_surface->pixels != the_buffer) {
		const VIDEO_MODE &mode = drv->mode;
		convert = (int)VIDEO_MODE_DEPTH == VIDEO_DEPTH_16BIT && guest_surface->w == (int)VIDEO_MODE_X &&
			guest_surface->h == (int)VIDEO_MODE_Y && Screen_blit;
		on = convert;
	}
	SDL_LockMutex(sdl_update_video_mutex);
	const bool fresh = !SDL_RectEmpty(&sdl_update_video_rect);
	const bool whole = on && (fresh ? mode == 2 : present_repeat_armed);
	SDL_UnlockMutex(sdl_update_video_mutex);
	present_repeat_armed = fresh;
	if (!whole)
		return;
	if (convert) {
		// The frame changes only on this thread, so it is the same here as
		// for any compare that copies it meanwhile
		const VIDEO_MODE &mode = drv->mode;
		const uint32 row_bytes = VIDEO_MODE_ROW_BYTES, line_bytes = VIDEO_MODE_X * 2;
		for (uint32 y = 0; y < VIDEO_MODE_Y; y++)
			Screen_blit((uint8 *)guest_surface->pixels + (size_t)y * guest_surface->pitch, the_buffer + (size_t)y * row_bytes, line_bytes);
	}
	SDL_LockMutex(sdl_update_video_mutex);
	sdl_update_video_rect = SDL_Rect{0, 0, guest_surface->w, guest_surface->h};
	SDL_UnlockMutex(sdl_update_video_mutex);
}

void VideoVBL(void)
{
	// Emergency quit requested? Then quit
	if (emerg_quit)
		QuitEmulator();
	frame_stats::Timer stats_vbl(frame_stats::VBL);

	// A picture an OpenGL swap did not wait for goes into its window
	GLVBL();

	// A right-click on its way to the guest as Control-click
	right_click_tick();

#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY)
		make_window_transparent(sdl_window);
	else
#endif
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		seamless_tick();
	else
#endif
	if (toggle_fullscreen)
		do_toggle_fullscreen();
	// SheepRazor: outside seamless mode, keep the front application awake
	// while the pointer moves (seamless.cpp, GuestWaitNextEvent)
#ifdef ENABLE_SEAMLESS
	if (!seamless_mode)
#endif
		seamless::WindowModeTick();

	if (gamma_test_new.exchange(false))
		video_set_gamma(256);
	present_repeat_check();
	present_sdl_video();
#ifndef USE_CPU_EMUL_SERVICES
	if (vbl_wake_on())
		SDL_SignalSemaphore(vbl_wake_sem);		// The redraw thread compares a set time from now
#endif

	// Temporarily give up frame buffer lock (this is the point where
	// we are suspended when the user presses Ctrl-Tab)
	uint64 stats_t = frame_stats::now();
	UNLOCK_FRAME_BUFFER;
	LOCK_FRAME_BUFFER;
	frame_stats::add(frame_stats::FB_LOCK, stats_t);

	// Execute video VBL
	stats_t = frame_stats::now();
	if (private_data != NULL && private_data->interruptsEnabled)
		VSLDoInterruptService(private_data->vslServiceID);
	{
		extern void VideoConnectInterrupt(void);
		VideoConnectInterrupt();
	}
	frame_stats::add(frame_stats::VBL_SERVICE, stats_t);
}
#else
void VideoInterrupt(void)
{
	// We must fill in the events queue in the same thread that did call SDL_SetVideoMode()
	SDL_PumpEvents();

	// Emergency quit requested? Then quit
	if (emerg_quit)
		QuitEmulator();

#ifdef VIDEO_CHROMAKEY
	if (display_type == DISPLAY_CHROMAKEY)
		make_window_transparent(sdl_window);
	else
#endif
	if (toggle_fullscreen)
		do_toggle_fullscreen();

	present_sdl_video();

	// Temporarily give up frame buffer lock (this is the point where
	// we are suspended when the user presses Ctrl-Tab)
	UNLOCK_FRAME_BUFFER;
	LOCK_FRAME_BUFFER;
}
#endif


/*
 *  Set palette
 */

#ifdef SHEEPSHAVER
void video_set_palette(void)
{
	monitor_desc * monitor = VideoMonitors[0];
	int n_colors = palette_size(monitor->get_current_mode().viAppleMode);
	uint8 pal[256 * 3];
	for (int c = 0; c < n_colors; c++) {
		pal[c*3 + 0] = mac_pal[c].red;
		pal[c*3 + 1] = mac_pal[c].green;
		pal[c*3 + 2] = mac_pal[c].blue;
	}
	monitor->set_palette(pal, n_colors);
}
	
bool video_gamma_test(int r, int g, int b)
{
	const int v[3] = { r, g, b };
	for (int c = 0; c < 3; c++)
		gamma_test[c] = v[c] < 0 ? 0 : v[c];
	gamma_test_new = true;
	return video_gamma_shown;
}

const uint8 *video_gamma_ramp(void)
{
	return gamma_lut_on() ? &gamma_lut[0][0] : NULL;
}

// Where in 'base' the value v is, for entry i of a ramp (as OpenGL's
// gamma_invert)
static int gamma_base_index(const uint8 *base, int v, int i)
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

// The video driver has a new gamma ramp in mac_gamma (256 entries). On the
// emulation thread. See gamma_lut.
void video_set_gamma(int n_colors)
{
	(void)n_colors;
	uint8 ramp[3][256], lut[3][256];
	bool set = false;
	if (video_gamma_shown) {
		bool identity = true, rising = true;
		for (int i = 0; i < 256; i++) {
			ramp[0][i] = mac_gamma[i].red;
			ramp[1][i] = mac_gamma[i].green;
			ramp[2][i] = mac_gamma[i].blue;
			for (int c = 0; c < 3; c++) {
				if (ramp[c][i] != i)
					identity = false;
				if (i > 0 && ramp[c][i] < ramp[c][i - 1])
					rising = false;
			}
		}
		if (!gamma_base_taken) {
			bool full = rising && !identity;
			for (int c = 0; c < 3; c++)
				if (ramp[c][0] != 0 || ramp[c][255] != 255)
					full = false;
			if (full) {
				memcpy(gamma_base, ramp, sizeof(ramp));
				gamma_base_taken = true;
			} else
				for (int i = 0; i < 256; i++)
					gamma_base[0][i] = gamma_base[1][i] = gamma_base[2][i] = i;
		}
		for (int c = 0; c < 3; c++) {
			const int scale = gamma_test[c];
			for (int i = 0; i < 256; i++) {
				lut[c][i] = gamma_base_index(gamma_base[c], std::min(255, ramp[c][i] * scale / 100), i);
				if (lut[c][i] != i)
					set = true;
			}
		}
	}
	if (set == gamma_lut_set && (!set || memcmp(lut, gamma_lut, sizeof(lut)) == 0))
		return;
	memcpy(gamma_lut, lut, sizeof(lut));
	gamma_lut_set = set;

	// The cursor's image is made again
	if (cursor_mutex) {
		SDL_LockMutex(cursor_mutex);
		memcpy(cursor_lut, lut, sizeof(lut));
		cursor_lut_set = set;
		cursor_lut_gen++;
		SDL_UnlockMutex(cursor_mutex);
		request_host_cursor();
	}

	// The whole frame is shown again at the next VBL, as after new colours
	// at 256 (update_palette); nothing to do at 256 colours and below
	static bool told = false;
	if (set && !told) {
		told = true;
		printf("Gamma: the guest set a ramp of its own (%d, %d, %d at 64, 128, 255 where the Mac's own has %d, %d, %d); "
			"the screen is shown through the difference\n", mac_gamma[64].red, mac_gamma[128].red, mac_gamma[255].red,
			gamma_base[0][64], gamma_base[0][128], gamma_base[0][255]);
	}
	if (!drv || !guest_surface || !sdl_update_video_mutex || SDL_BITSPERPIXEL(guest_surface->format) <= 8)
		return;
	SDL_LockMutex(sdl_update_video_mutex);
	sdl_update_video_rect = SDL_Rect{0, 0, guest_surface->w, guest_surface->h};
#ifdef ENABLE_SEAMLESS
	seamless_changed_rect = sdl_update_video_rect;
#endif
	SDL_UnlockMutex(sdl_update_video_mutex);
}
#endif
	
void SDL_monitor_desc::set_palette(uint8 *pal, int num_in)
{
	
	const VIDEO_MODE &mode = get_current_mode();
	
	LOCK_PALETTE;

	// Convert colors to XColor array
	int num_out = 256;
	bool stretch = false;
	
	if (!sdl_palette) {
		sdl_palette = SDL_CreatePalette(num_out);
	}
	
	SDL_Color *p = sdl_palette->colors;
	for (int i=0; i<num_out; i++) {
		int c = (stretch ? (i * num_in) / num_out : i);
		p->r = pal[c*3 + 0] * 0x0101;
		p->g = pal[c*3 + 1] * 0x0101;
		p->b = pal[c*3 + 2] * 0x0101;
		p++;
	}

	// Recalculate pixel color expansion map
	if (!IsDirectMode(mode)) {
		for (int i=0; i<256; i++) {
			int c = i & (num_in-1); // If there are less than 256 colors, we repeat the first entries (this makes color expansion easier)
			ExpandMap[i] = SDL_MapRGB(SDL_GetPixelFormatDetails(drv->s->format), NULL, pal[c*3+0], pal[c*3+1], pal[c*3+2]);
		}

#ifdef ENABLE_VOSF
		if (use_vosf) {
			// We have to redraw everything because the interpretation of pixel values changed
			LOCK_VOSF;
			PFLAG_SET_ALL;
			UNLOCK_VOSF;
			memset(the_buffer_copy, 0, VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y);
		}
#endif
	}

	// Tell redraw thread to change palette
	sdl_palette_changed = true;

	UNLOCK_PALETTE;
}
	
void SDL_monitor_desc::set_gamma(uint8 *gamma, int num_in)
{
	// handle the gamma ramp
		
	if (gamma[0] == 127 && gamma[num_in*3-1] == 127) // solid grey
		return; // ignore

	uint16 red[256];
	uint16 green[256];
	uint16 blue[256];
	
	int repeats = 256 / num_in;
			
	for (int i = 0; i < num_in; i++) {
		for (int j = 0; j < repeats; j++) {
			red[i*repeats + j] = gamma[i*3 + 0] << 8;
			green[i*repeats + j] = gamma[i*3 + 1] << 8;
			blue[i*repeats + j] = gamma[i*3 + 2] << 8;
		}
	}

	// fill remaining entries (if any) with last value
	for (int i = num_in * repeats; i < 256; i++) {
		red[i] = gamma[(num_in - 1) * 3] << 8;
		green[i] = gamma[(num_in - 1) * 3 + 1] << 8;
		blue[i] = gamma[(num_in - 1) * 3 + 2] << 8;
	}
	
	bool changed = (memcmp(red, last_gamma_red, 512) != 0 ||
					memcmp(green, last_gamma_green, 512) != 0 ||
					memcmp(blue, last_gamma_blue, 512) != 0);
	
	if (changed) {
		memcpy(last_gamma_red, red, 512);
		memcpy(last_gamma_green, green, 512);
		memcpy(last_gamma_blue, blue, 512);
		ApplyGammaRamp();
	}

}



/*
 *  Switch video mode
 */

#ifdef SHEEPSHAVER
// The host display has a new size. Offer the guest one
// resolution of that size, under a new ID, and keep the mode it is in until
// it has switched. Called from the VBL interrupt.
bool video_new_display_size(int w, int h)
{
	const VideoInfo cur = VModes[cur_mode];
	if ((int)cur.viXsize == w && (int)cur.viYsize == h)
		return false;
#ifdef ENABLE_SEAMLESS
	// Not while a program has the guest at a smaller standard size: the
	// modes kept below would be that size's, and the one hidden from the
	// guest the one it is in. The size is asked for again once it is back
	// at the display's (seamless_follow_display()).
	if (seamless_mode && seamless_size_id && cur.viAppleID != seamless_size_id) {
		seamless::DebugLog("modes: display size %dx%d not offered, the guest is at %dx%d (a program's)", w, h, (int)cur.viXsize, (int)cur.viYsize);
		return false;
	}
#endif
	const uint32 new_id = cur.viAppleID == APPLE_CUSTOM ? APPLE_CUSTOM2 : APPLE_CUSTOM;
	std::vector<VIDEO_MODE> keep;
	int max_depth = VIDEO_DEPTH_1BIT;
	for (size_t i = 0; i < VideoModes.size(); i++) {
		if (VideoModes[i].viAppleID == cur.viAppleID) {
			keep.push_back(VideoModes[i]);
			if ((int)VideoModes[i].viAppleMode > max_depth)
				max_depth = VideoModes[i].viAppleMode;
		}
	}

	// The redraw thread reads the table: stop it meanwhile
	thread_stop_ack = false;
	thread_stop_req = true;
	while (!thread_stop_ack) ;

	VideoModes = keep;
	bool added = false;
	for (int d = VIDEO_DEPTH_1BIT; d <= max_depth; d++) {
		const size_t before = VideoModes.size();
		add_mode(cur.viType, w, h, 0, TrivialBytesPerRow(w, (video_depth)d), d);
		if (VideoModes.size() > before) {
			VideoModes.back().viAppleID = new_id;
			added = true;
		}
	}
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && added) {
		seamless_size_id = new_id;
		add_seamless_standard_modes(cur.viType, w, h, max_depth);	// Those that fit on this display
	}
#endif
	for (size_t i = 0; i < VideoModes.size(); i++) {
		VModes[i] = VideoModes[i];
		if (VModes[i].viAppleID == cur.viAppleID && VModes[i].viAppleMode == cur.viAppleMode)
			cur_mode = i;
	}
	VideoInfo *p = &VModes[VideoModes.size()];
	p->viType = DIS_INVALID;
	p->viRowBytes = 0;
	p->viXsize = p->viYsize = 0;
	p->viAppleMode = 0;
	p->viAppleID = 0;
	thread_stop_req = false;
	return added;		// False: nothing new to offer, the table is as it was
}

// The resolution the size of the host display, marked the default in the
// mode list (video.cpp, GetModeTiming): in seamless mode with smaller
// standard sizes offered beside it, else 0 (nothing marked, as before).
uint32 video_display_size_id(void)
{
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && seamless_modes_on())
		return seamless_size_id;
#endif
	return 0;
}

// Standard sizes held back from the Display Manager until it has picked its
// start-up mode (video.cpp, mode_held): in seamless mode the smaller ones,
// in window mode the ones added by add_window_standard_modes (the rest of the
// list stays, so the Display Manager sees what it always has). Its pick
// would otherwise be the largest mode offered, the display's own size.
bool video_has_held_sizes(void)
{
	if (video_display_size_id())
		return true;
#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
	return window_sizes_offered;
#else
	return false;
#endif
}

bool video_mode_held(uint32 id)
{
	if (video_display_size_id())
		return id != video_display_size_id();
#if defined(ENABLE_SEAMLESS) && defined(SHEEPSHAVER)
	for (size_t i = 0; i < window_size_ids.size(); i++)
		if (window_size_ids[i] == id)
			return true;
#endif
	return false;
}

int16 video_mode_change(VidLocals *csSave, uint32 ParamPtr)
{
	/* return if no mode change */
	if ((csSave->saveData == ReadMacInt32(ParamPtr + csData)) &&
	    (csSave->saveMode == ReadMacInt16(ParamPtr + csMode))) return noErr;

	/* first find video mode in table */
	for (int i=0; VModes[i].viType != DIS_INVALID; i++) {
		if ((ReadMacInt16(ParamPtr + csMode) == VModes[i].viAppleMode) &&
		    (ReadMacInt32(ParamPtr + csData) == VModes[i].viAppleID)) {
			csSave->saveMode = ReadMacInt16(ParamPtr + csMode);
			csSave->saveData = ReadMacInt32(ParamPtr + csData);
			csSave->savePage = ReadMacInt16(ParamPtr + csPage);

			// Disable interrupts and pause redraw thread
			DisableInterrupt();
			thread_stop_ack = false;
			thread_stop_req = true;
			while (!thread_stop_ack) ;

			cur_mode = i;
			monitor_desc *monitor = VideoMonitors[0];
			monitor->switch_to_current_mode();

			WriteMacInt32(ParamPtr + csBaseAddr, screen_base);
			csSave->saveBaseAddr=screen_base;
			csSave->saveData=VModes[cur_mode].viAppleID;/* First mode ... */
			csSave->saveMode=VModes[cur_mode].viAppleMode;

			// Enable interrupts and resume redraw thread
			thread_stop_req = false;
			EnableInterrupt();
			return noErr;
		}
	}
	return paramErr;
}
#endif

#ifdef SHEEPSHAVER
static bool is_cursor_in_mac_screen()
{
	int windowX, windowY;
	float cursorX, cursorY;
	int deltaX, deltaY;
	bool out;
	
	// TODO figure out a check for full screen mode
	if (display_type == DISPLAY_SCREEN)
		return true; 

	if (display_type == DISPLAY_WINDOW) {

		if (sdl_window == NULL || SDL_GetMouseFocus() != sdl_window)
			return false;

		SDL_GetWindowPosition(sdl_window, &windowX, &windowY);
		SDL_GetGlobalMouseState(&cursorX, &cursorY);
		deltaX = (int)cursorX - windowX;
		deltaY = (int)cursorY - windowY;
		D(bug("cursor relative {%d,%d}\n", deltaX, deltaY));
		const VIDEO_MODE &mode = drv->mode;
		float m = get_mag_rate();
		out = deltaX >= 0 && deltaX < VIDEO_MODE_X * m &&
				deltaY >= 0 && deltaY < VIDEO_MODE_Y * m;
		D(bug("cursor in window? %s\n", out? "yes" : "no"));
		return out;
	}

	return false;
}
#endif
	
void SDL_monitor_desc::switch_to_current_mode(void)
{
	// Close and reopen display
	LOCK_EVENTS;
	video_close();
	video_open();
	UNLOCK_EVENTS;

	if (drv == NULL) {
		ErrorAlert(STR_OPEN_WINDOW_ERR);
		QuitEmulator();
	}
}


/*
 *  Can we set the MacOS cursor image into the window?
 */

#ifdef SHEEPSHAVER
bool video_can_change_cursor(void)
{
#ifdef ENABLE_SEAMLESS
	// Seamless mode always shows the guest cursor as the host cursor; a
	// cursor drawn into the frame would be left behind in guest windows.
	if (seamless_mode)
		return true;
#endif
	return PrefsFindBool("hardcursor");		// SheepRazor: true by default (prefs_items.cpp)
}
#endif


/*
 *  Set cursor image for window
 */

#ifdef SHEEPSHAVER
// SheepRazor: the driver's cursor, hot spot or visibility changed (see
// apply_host_cursor())
void video_set_cursor(void)
{
	if (!cursor_mutex)
		return;
	SDL_LockMutex(cursor_mutex);
	cursor_want = MacCursorImage;
	// Shown while the guest shows it on any of its displays: on another
	// display than the first, the first has it hidden
	cursor_want_visible = private_data == NULL || VideoCursorShown();
	SDL_UnlockMutex(cursor_mutex);
	request_host_cursor();
}

// Let go of with the hotkey while a program has the mouse, the guest's
// cursor is the program's, and a game has it hidden: the host's, which
// follows it, was hidden too, and nothing showed where the pointer was. Until
// the program has the mouse again, the host shows its own arrow. Decided on
// the redraw thread; apply_host_cursor() shows it, on the main thread.
static void host_arrow(bool show)
{
	static bool shown = false;
	if (show == shown || !cursor_mutex)
		return;
	shown = show;
	SDL_LockMutex(cursor_mutex);
	cursor_want_arrow = show;
	SDL_UnlockMutex(cursor_mutex);
	request_host_cursor();
#ifdef ENABLE_SEAMLESS
	if (seamless_mode)
		seamless::DebugLog("mouse: the host's own arrow %s", show ? "shown, the mouse let go of by hand" : "no longer shown");
#endif
}
#endif


/*
 *  Keyboard-related utilify functions
 */

static bool is_hotkey_down(SDL_KeyboardEvent const &key)
{
	int hotkey = PrefsFindInt32("hotkey");
	if (!hotkey) hotkey = 1;
	return (ctrl_down || (key.mod & SDL_KMOD_CTRL) || !(hotkey & 1)) &&
			(opt_down || (key.mod & SDL_KMOD_ALT) || !(hotkey & 2)) &&
			(cmd_down || (key.mod & SDL_KMOD_GUI) || !(hotkey & 4));
}

static int modify_opt_cmd(int code) {
	static bool f, c;
	if (!f) {
		f = true;
		c = PrefsFindBool("swap_opt_cmd");
	}
	if (c) {
		switch (code) {
			case 0x37: return 0x3a;
			case 0x3a: return 0x37;
		}
	}
	return code;
}

/*
 *  Translate key event to Mac keycode, returns CODE_INVALID if no keycode was found
 *  and CODE_HOTKEY if the key was recognized as a hotkey
 */

static int event2keycode(SDL_KeyboardEvent const &key, bool key_down)
{
	switch (key.key) {
	case SDLK_A: return 0x00;
	case SDLK_B: return 0x0b;
	case SDLK_C: return 0x08;
	case SDLK_D: return 0x02;
	case SDLK_E: return 0x0e;
	case SDLK_F: return 0x03;
	case SDLK_G: return 0x05;
	case SDLK_H: return 0x04;
	case SDLK_I: return 0x22;
	case SDLK_J: return 0x26;
	case SDLK_K: return 0x28;
	case SDLK_L: return 0x25;
	case SDLK_M: return 0x2e;
	case SDLK_N: return 0x2d;
	case SDLK_O: return 0x1f;
	case SDLK_P: return 0x23;
	case SDLK_Q: return 0x0c;
	case SDLK_R: return 0x0f;
	case SDLK_S: return 0x01;
	case SDLK_T: return 0x11;
	case SDLK_U: return 0x20;
	case SDLK_V: return 0x09;
	case SDLK_W: return 0x0d;
	case SDLK_X: return 0x07;
	case SDLK_Y: return 0x10;
	case SDLK_Z: return 0x06;

	case SDLK_1: case SDLK_EXCLAIM: return 0x12;
	case SDLK_2: case SDLK_AT: return 0x13;
	case SDLK_3: case SDLK_HASH: return 0x14;
	case SDLK_4: case SDLK_DOLLAR: return 0x15;
	case SDLK_5: return 0x17;
	case SDLK_6: return 0x16;
	case SDLK_7: return 0x1a;
	case SDLK_8: return 0x1c;
	case SDLK_9: return 0x19;
	case SDLK_0: return 0x1d;

	case SDLK_GRAVE: case 167: return 0x32;
	case SDLK_MINUS: case SDLK_UNDERSCORE: return 0x1b;
	case SDLK_EQUALS: case SDLK_PLUS: return 0x18;
	case SDLK_LEFTBRACKET: return 0x21;
	case SDLK_RIGHTBRACKET: return 0x1e;
	case SDLK_BACKSLASH: return 0x2a;
	case SDLK_SEMICOLON: case SDLK_COLON: return 0x29;
	case SDLK_APOSTROPHE: case SDLK_DBLAPOSTROPHE: return 0x27;
	case SDLK_COMMA: case SDLK_LESS: return 0x2b;
	case SDLK_PERIOD: case SDLK_GREATER: return 0x2f;
	case SDLK_SLASH: case SDLK_QUESTION: return 0x2c;

	case SDLK_TAB: if (is_hotkey_down(key)) {if (!key_down) drv->suspend(); return CODE_HOTKEY;} else return 0x30;
	case SDLK_RETURN: if (is_hotkey_down(key)) {if (!key_down) toggle_fullscreen = true; return CODE_HOTKEY;} else return 0x24;
	case SDLK_SPACE: return 0x31;
	case SDLK_BACKSPACE: return 0x33;

	case SDLK_DELETE: return 0x75;
	case SDLK_INSERT: return 0x72;
	case SDLK_HOME: case SDLK_HELP: return 0x73;
	case SDLK_END: return 0x77;
	case SDLK_PAGEUP: return 0x74;
	case SDLK_PAGEDOWN: return 0x79;

	case SDLK_LCTRL: return 0x36;
	case SDLK_RCTRL: return 0x36;
	case SDLK_LSHIFT: return 0x38;
	case SDLK_RSHIFT: return 0x38;
	case SDLK_LALT: case SDLK_RALT: return 0x3a;
	case SDLK_LGUI: case SDLK_RGUI: return 0x37;
	case SDLK_MENU: return 0x32;
	case SDLK_CAPSLOCK: return 0x39;
	case SDLK_NUMLOCKCLEAR: return 0x47;

	case SDLK_UP: return 0x3e;
	case SDLK_DOWN: return 0x3d;
	case SDLK_LEFT: return 0x3b;
	case SDLK_RIGHT: return 0x3c;

	case SDLK_ESCAPE: if (is_hotkey_down(key)) {if (!key_down) { quit_full_screen = true; emerg_quit = true; } return CODE_HOTKEY;} else return 0x35;

	case SDLK_F1: if (is_hotkey_down(key)) {if (!key_down) SysMountFirstFloppy(); return CODE_HOTKEY;} else return 0x7a;
	case SDLK_F2:
#ifdef ENABLE_SEAMLESS
		// Hotkey-F2: show or hide the guest desktop in seamless mode
		// (done in the key-down handler, once)
		if (seamless_mode && (is_hotkey_down(key) || seamless_f2_hotkey)) return CODE_HOTKEY;
#endif
		return 0x78;
	case SDLK_F3: return 0x63;
	case SDLK_F4: return 0x76;
	case SDLK_F5: return 0x60;
	case SDLK_F6: return 0x61;
	case SDLK_F7: return 0x62;
	case SDLK_F8: return 0x64;
	case SDLK_F9: return 0x65;
	case SDLK_F10: return 0x6d;
	case SDLK_F11: return 0x67;
	case SDLK_F12: return 0x6f;

	case SDLK_PRINTSCREEN: return 0x69;
	case SDLK_SCROLLLOCK: return 0x6b;
	case SDLK_PAUSE: return 0x71;

	case SDLK_KP_0: return 0x52;
	case SDLK_KP_1: return 0x53;
	case SDLK_KP_2: return 0x54;
	case SDLK_KP_3: return 0x55;
	case SDLK_KP_4: return 0x56;
	case SDLK_KP_5: return 0x57;
	case SDLK_KP_6: return 0x58;
	case SDLK_KP_7: return 0x59;
	case SDLK_KP_8: return 0x5b;
	case SDLK_KP_9: return 0x5c;
	case SDLK_KP_PERIOD: return 0x41;
	case SDLK_KP_PLUS: return 0x45;
	case SDLK_KP_MINUS: return 0x4e;
	case SDLK_KP_MULTIPLY: return 0x43;
	case SDLK_KP_DIVIDE: return 0x4b;
	case SDLK_KP_ENTER: return 0x4c;
	case SDLK_KP_EQUALS: return 0x51;
	}
	D(bug("Unhandled SDL keysym: %d\n", key.sym));
	return CODE_INVALID;
}

static void force_complete_window_refresh()
{
	if (display_type == DISPLAY_WINDOW) {
#ifdef ENABLE_VOSF
		if (use_vosf) {	// VOSF refresh
			LOCK_VOSF;
			PFLAG_SET_ALL;
			UNLOCK_VOSF;
		}
#endif
		// Ensure each byte of the_buffer_copy differs from the_buffer to force a full update.
		const VIDEO_MODE &mode = VideoMonitors[0]->get_current_mode();
		const int len = VIDEO_MODE_ROW_BYTES * VIDEO_MODE_Y;
		for (int i = 0; i < len; i++)
			the_buffer_copy[i] = !the_buffer[i];
	}
}

/*
 *  SDL event handling
 */

// possible return codes for SDL-registered event watches
enum {
	EVENT_DROP_FROM_QUEUE = 0,
	EVENT_ADD_TO_QUEUE    = 1
};

// Some events need to be processed in the host-app's main thread, due to
// host-OS requirements.
//
// This function is called by SDL, whenever it generates an SDL_Event.  It has
// the ability to process events, and optionally, to prevent them from being
// added to SDL's event queue (and retrieve-able via SDL_PeepEvents(), etc.)
static bool SDLCALL on_sdl_event_generated(void *userdata, SDL_Event *event)
{
#ifdef ENABLE_SEAMLESS
	if (seamless_mode && event->type >= SDL_EVENT_DISPLAY_FIRST && event->type <= SDL_EVENT_DISPLAY_LAST) {
		// A display came, went, moved or changed its mode. They come in
		// bursts; seamless_follow_display() looks once they have settled.
		static const char *names[] = { "orientation", "added", "removed", "moved", "desktop mode changed",
			"current mode changed", "content scale changed", "usable bounds changed" };
		const unsigned n = event->type - SDL_EVENT_DISPLAY_FIRST;
		SDL_Rect r = { 0, 0, 0, 0 };
		SDL_GetDisplayBounds(event->display.displayID, &r);
		seamless::DebugLog("display event: %s, display %u, now at %d,%d %dx%d%s", n < 8 ? names[n] : "?",
			(unsigned)event->display.displayID, r.x, r.y, r.w, r.h,
			event->display.displayID == SDL_GetPrimaryDisplay() ? " (primary)" : "");
		seamless_displays_changed = true;
	}
#endif
#ifdef SHEEPSHAVER
	// SheepRazor: the host cursor follows the window's scale
	if (event->type == SDL_EVENT_WINDOW_RESIZED || event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
		event->type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
		request_host_cursor();
#endif
	switch (event->type) {
		// (hotkey-F5 is handled with the other keys, in handle_events())
		case SDL_EVENT_DROP_FILE:
			CDROMDrop(event->drop.data);
			return EVENT_DROP_FROM_QUEUE;
			break;
	}
	
	return EVENT_ADD_TO_QUEUE;
}


static void handle_events(void)
{
	SDL_Event events[10];
	const int n_max_events = sizeof(events) / sizeof(events[0]);
	int n_events;

	while ((n_events = SDL_PeepEvents(events, n_max_events, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST)) > 0) {
		SDL_AddAtomicInt(&host_input_count, 1);
		for (int i = 0; i < n_events; i++) {
			SDL_Event & event = events[i];

#ifdef SHEEPSHAVER
			// Game controllers, for InputSprocket
			if (GamepadEvent(&event))
				continue;
#endif

			switch (event.type) {

			// Mouse button
			case SDL_EVENT_MOUSE_BUTTON_DOWN: {
				unsigned int button = event.button.button;
#ifdef ENABLE_SEAMLESS
				if (seamless_mode && !mouse_grabbed) {	// (grabbed, every press is the program's, as in a window)
					// A press away from everything the guest shows is not for
					// the guest (seen when the overlay took a click it was
					// supposed to let through)
					const bool ours = seamless_pointer_on_guest();
					seamless::DebugLog("button %u down in SDL window %u (overlay is %u) at %d,%d: %s", button, (unsigned)event.button.windowID,
						(unsigned)SDL_GetWindowID(sdl_window), seamless_px, seamless_py, ours ? "sent to guest" : "DROPPED, not over the guest");
					if (button < 8 && !ours) {
						seamless_swallowed[button] = true;
						break;
					}
					seamless_feed_pointer();	// The click must land where the pointer is now
					// A press in one of the guest's own windows while the
					// whole guest screen is away in its Space: the user is
					// back on the ordinary desktop, where the overlay (drag
					// outlines, menus) is needed. End desktop mode.
					// (A window the guest opens meanwhile is held back until
					// desktop mode is over; see HostFrame.)
					// (Not while the Space is on its way in: a press then is
					// no sign the user has gone back)
					if (seamless::space_mode && seamless_space_reached && event.button.windowID != SDL_GetWindowID(sdl_window)
					 && !seamless_window_on_active_space(sdl_window)) {
						seamless::DebugLog("desktop mode: press in a guest window on another Space, leaving");
						seamless::SetShowDesktop(false);
					}
				}
#endif
				if (button == SDL_BUTTON_LEFT)
					ADBMouseDown(0);
				else if (button == SDL_BUTTON_RIGHT)
					VideoRightButton(true);
				else if (button == SDL_BUTTON_MIDDLE)
					ADBMouseDown(2);
				break;
			}
			case SDL_EVENT_MOUSE_BUTTON_UP: {
				unsigned int button = event.button.button;
#ifdef ENABLE_SEAMLESS
				if (seamless_mode) {
					if (button < 8 && seamless_swallowed[button]) {
						seamless_swallowed[button] = false;
						break;
					}
					seamless_feed_pointer();
				}
#endif
				if (button == SDL_BUTTON_LEFT)
					ADBMouseUp(0);
				else if (button == SDL_BUTTON_RIGHT)
					VideoRightButton(false);
				else if (button == SDL_BUTTON_MIDDLE)
					ADBMouseUp(2);
				break;
			}

			// Mouse moved
			case SDL_EVENT_MOUSE_MOTION:
				if (mouse_grabbed) {
					drv->mouse_moved(event.motion.xrel, event.motion.yrel);
				} else {
#ifdef ENABLE_SEAMLESS
					if (seamless_mode)
						break;					// The VBL tick tracks the pointer
#endif
					SDL_ConvertEventToRenderCoordinates(sdl_renderer, &event);
#ifdef VIDEO_CHROMAKEY
					if (display_type == DISPLAY_CHROMAKEY) {
						int xl, yl;
						ADBGetPosition(xl, yl);
						uint8 *p = (uint8 *)host_surface->pixels;
						const int OFS = 2;
						if (xl >= OFS) p += (xl - OFS) * SDL_GetPixelFormatDetails(host_surface->format)->bytes_per_pixel;
						if (yl >= OFS) p += (yl - OFS) * host_surface->pitch;
						set_mouse_ignore(sdl_window, *(uint32 *)p == VIDEO_CHROMAKEY);
					}
#endif
					drv->mouse_moved(event.motion.x, event.motion.y);
				}
				break;

			case SDL_EVENT_MOUSE_WHEEL:
				if (!event.wheel.y) break;
				if (!mouse_wheel_mode) {
					int key = (event.wheel.y < 0) ^ mouse_wheel_reverse ? 0x79 : 0x74;	// Page up/down
					ADBKeyDown(key);
					ADBKeyUp(key);
				}
				else {
					int key = (event.wheel.y < 0) ^ mouse_wheel_reverse ? 0x3d : 0x3e;	// Cursor up/down
					for (int i = 0; i < mouse_wheel_lines; i++) {
						ADBKeyDown(key);
						ADBKeyUp(key);
					}
				}
			break;

			// Keyboard
			case SDL_EVENT_KEY_DOWN: {
				if (event.key.repeat)
					break;
#ifdef ENABLE_SEAMLESS
				// Hotkey-F2 shows or hides the guest desktop. It acts when
				// F2 goes down: acting on its release, as the other hotkeys
				// do, missed it whenever Control was let go first.
				if (seamless_mode && event.key.key == SDLK_F2 && is_hotkey_down(event.key)) {
					seamless_f2_hotkey = true;
					if (seamless_program && seamless::ShowDesktop()) {
						// A program has the guest screen at its own size:
						// desktop mode is the only way it is shown
						seamless::DebugLog("hotkey-F2: ignored, the guest is at a program's size");
						break;
					}
					seamless::SetShowDesktop(!seamless::ShowDesktop());
					seamless::DebugLog("hotkey-F2: desktop %s", seamless::ShowDesktop() ? "shown" : "hidden");
					break;
				}
#endif
				// Hotkey-F5 grabs or lets go of the mouse. As hotkey-F2, it
				// acts when F5 goes down, and neither the press nor the
				// release reaches the guest. (It used to act on the release
				// and let the press through, with no release after it.)
				if (event.key.key == SDLK_F5 && is_hotkey_down(event.key)) {	// SheepRazor: with hardcursor too
					f5_hotkey = true;
					hotkey_mouse_grab();
					break;
				}
				int code = CODE_INVALID;
				if (use_keycodes && event2keycode(event.key, true) != CODE_HOTKEY)
					code = keycode_table[event.key.scancode & 0xff];
				if (code == CODE_INVALID)
					code = event2keycode(event.key, true);
				if (code >= 0) {
					if (!emul_suspended) {
						code = modify_opt_cmd(code);
						if (code != 0x39)
							ADBKeyDown(code);
						if (code == 0x36)
							ctrl_down = true;
						if (code == 0x3a)
							opt_down = true;
						if (code == 0x37)
							cmd_down = true;
						
					} else {
						if (code == 0x31)
							drv->resume();	// Space wakes us up
					}
				}
				break;
			}
			case SDL_EVENT_KEY_UP: {
#ifdef ENABLE_SEAMLESS
				if (seamless_mode && event.key.key == SDLK_F2 && seamless_f2_hotkey) {
					seamless_f2_hotkey = false;		// Its release is not for the guest either
					break;
				}
#endif
				if (event.key.key == SDLK_F5 && f5_hotkey) {
					f5_hotkey = false;
					break;
				}
				int code = CODE_INVALID;
				if (use_keycodes && event2keycode(event.key, false) != CODE_HOTKEY)
					code = keycode_table[event.key.scancode & 0xff];
				if (code == CODE_INVALID)
					code = event2keycode(event.key, false);
				if (code >= 0) {
					code = modify_opt_cmd(code);
					if (code == 0x39)
						(SDL_GetModState() & SDL_KMOD_CAPS ? ADBKeyDown : ADBKeyUp)(code);
					else
						ADBKeyUp(code);
					if (code == 0x36)
						ctrl_down = false;
					if (code == 0x3a)
						opt_down = false;
					if (code == 0x37)
						cmd_down = false;
				}
				break;
			}
			
			case SDL_EVENT_WINDOW_EXPOSED:
				// Hidden parts exposed, force complete refresh of window
				force_complete_window_refresh();
				break;
					
#ifdef ENABLE_SEAMLESS
			case SDL_EVENT_WINDOW_FOCUS_GAINED:
				if (seamless_per_window)
					seamless::HostFocusGained(event.window.windowID);
				break;
#endif

			case SDL_EVENT_WINDOW_RESTORED:
				// Force a complete window refresh when activating, to avoid redraw artifacts otherwise.
				force_complete_window_refresh();
				break;

			// Window "close" widget clicked
			case SDL_EVENT_QUIT:
				if (SDL_GetModState() & (SDL_KMOD_LALT | SDL_KMOD_RALT)) break;
				ADBKeyDown(0x7f);	// Power key
				ADBKeyUp(0x7f);
				break;
			}
		}
	}
}


/*
 *  Window display update
 */

// Static display update (fixed frame rate, but incremental)
static void update_display_static(driver_base *drv)
{
	// Incremental update code
	int wide = 0, high = 0;
	uint32 x1, x2, y1, y2;
	const VIDEO_MODE &mode = drv->mode;
	int bytes_per_row = VIDEO_MODE_ROW_BYTES;
	uint8 *p, *p2;
	uint32 x2_clipped, wide_clipped;

	// Check for first line from top and first line from bottom that have changed
	y1 = 0;
	for (uint32 j = 0; j < VIDEO_MODE_Y; j++) {
		if (memcmp(&the_buffer[j * bytes_per_row], &the_buffer_copy[j * bytes_per_row], bytes_per_row)) {
			y1 = j;
			break;
		}
	}
	y2 = y1 - 1;
	for (uint32 j = VIDEO_MODE_Y; j-- > y1; ) {
		if (memcmp(&the_buffer[j * bytes_per_row], &the_buffer_copy[j * bytes_per_row], bytes_per_row)) {
			y2 = j;
			break;
		}
	}
	high = y2 - y1 + 1;

	// Check for first column from left and first column from right that have changed
	if (high) {
		if ((int)VIDEO_MODE_DEPTH < (int)VIDEO_DEPTH_8BIT) {
			const int src_bytes_per_row = bytes_per_row;
			const int dst_bytes_per_row = drv->s->pitch;
			const int pixels_per_byte = 8/mac_depth_of_video_depth(VIDEO_MODE_DEPTH);

			const uint32 line_len = TrivialBytesPerRow(VIDEO_MODE_X, VIDEO_MODE_DEPTH);
			
			x1 = line_len;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				for (uint32 i = 0; i < x1; i++) {
					if (*p != *p2) {
						x1 = i;
						break;
					}
					p++; p2++;
				}
			}
			x2 = x1;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				p += bytes_per_row;
				p2 += bytes_per_row;
				for (uint32 i = line_len; i > x2; i--) {
					p--; p2--;
					if (*p != *p2) {
						x2 = i;
						break;
					}
				}
			}

			x1 *= pixels_per_byte;
			x2 *= pixels_per_byte;
			wide = x2 - x1;
			x2_clipped = x2 > VIDEO_MODE_X? VIDEO_MODE_X : x2;
			wide_clipped = x2_clipped - x1;

			// Update copy of the_buffer
			if (high && wide) {

				// Lock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_LockSurface(drv->s);

				// Blit to screen surface
				int si = y1 * src_bytes_per_row + (x1 / pixels_per_byte);
				int di = y1 * dst_bytes_per_row + x1;
				for (uint32 j = y1; j <= y2; j++) {
					memcpy(the_buffer_copy + si, the_buffer + si, wide / pixels_per_byte);
					Screen_blit((uint8 *)drv->s->pixels + di, the_buffer + si, wide / pixels_per_byte);
					si += src_bytes_per_row;
					di += dst_bytes_per_row;
				}

				// Unlock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_UnlockSurface(drv->s);

				// Refresh display
				update_sdl_video(drv->s, x1, y1, wide_clipped, high);
			}

		} else {
			const int bytes_per_pixel = VIDEO_MODE_ROW_BYTES / VIDEO_MODE_X;
			const int dst_bytes_per_row = drv->s->pitch;

			x1 = VIDEO_MODE_X;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				for (uint32 i = 0; i < x1 * bytes_per_pixel; i++) {
					if (*p != *p2) {
						x1 = i / bytes_per_pixel;
						break;
					}
					p++; p2++;
				}
			}
			x2 = x1;
			for (uint32 j = y1; j <= y2; j++) {
				p = &the_buffer[j * bytes_per_row];
				p2 = &the_buffer_copy[j * bytes_per_row];
				p += bytes_per_row;
				p2 += bytes_per_row;
				for (uint32 i = VIDEO_MODE_X * bytes_per_pixel; i > x2 * bytes_per_pixel; i--) {
					p--;
					p2--;
					if (*p != *p2) {
						x2 = i / bytes_per_pixel;
						break;
					}
				}
			}
			wide = x2 - x1;

			// Update copy of the_buffer
			if (high && wide) {

				// Lock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_LockSurface(drv->s);

				// Blit to screen surface
				for (uint32 j = y1; j <= y2; j++) {
					uint32 i = j * bytes_per_row + x1 * bytes_per_pixel;
					int dst_i = j * dst_bytes_per_row + x1 * bytes_per_pixel;
					memcpy(the_buffer_copy + i, the_buffer + i, bytes_per_pixel * wide);
					Screen_blit((uint8 *)drv->s->pixels + dst_i, the_buffer + i, bytes_per_pixel * wide);
				}

				// Unlock surface, if required
				if (SDL_MUSTLOCK(drv->s))
					SDL_UnlockSurface(drv->s);

				// Refresh display
				update_sdl_video(drv->s, x1, y1, wide, high);
			}
		}
	}
}

// Static display update (fixed frame rate, bounding boxes based)
// XXX use NQD bounding boxes to help detect dirty areas?
static uint64 compare_copied;			// Bytes the last compare copied (frame_stats)

// SheepRazor: a compare of the whole frame at every refresh reads the frame
// and its copy from end to end, 39 MB for 3440x1430 in millions of colours,
// 120 times a second in seamless mode, while what changes is mostly where it
// changed a moment ago. So, where the refresh runs faster than the guest's
// own 60 Hz, only every second compare takes the whole frame. The one
// between looks at the bands of 64 lines that changed within the last
// second, and in each only from the first box that changed to the last. A
// change somewhere new is then found at most one refresh later, at 60 Hz as
// in window mode. SS_COMPARE_COLD=1 compares the whole frame every time, as
// before; N has every Nth compare take the whole frame.
struct CompareBand {
	uint32 x0, x1;						// Pixels, from the first box that changed to the end of the last
	uint32 changed;						// The compare that last found a change here (0: none yet)
};
static std::vector<CompareBand> compare_bands;
static uint32 compare_bands_w = 0;
static uint32 compare_pass = 0;
const uint32 COMPARE_HOT_PASSES = 120;	// A band stays hot for this many compares after its last change

static uint32 compare_cold_every(void)
{
	static int n = -1;
	if (n < 0) {
		const char *e = getenv("SS_COMPARE_COLD");
		n = e ? atoi(e) : 2;
		if (n < 1 || n > 16)
			n = 2;
	}
#ifdef ENABLE_SEAMLESS
	if (seamless_fast_refresh && seamless_mode)
		return (uint32)n;
#endif
	return 1;							// At 60 Hz every compare takes the whole frame
}

static bool update_display_static_bbox(driver_base *drv, bool whole)
{
	const VIDEO_MODE &mode = drv->mode;
	compare_copied = 0;
	uint64 range = 0;
	bool blit = (int)VIDEO_MODE_DEPTH == VIDEO_DEPTH_16BIT;

	// Allocate bounding boxes for SDL_UpdateRects()
	const uint32 N_PIXELS = 64;
	const uint32 n_x_boxes = (VIDEO_MODE_X + N_PIXELS - 1) / N_PIXELS;
	const uint32 n_y_boxes = (VIDEO_MODE_Y + N_PIXELS - 1) / N_PIXELS;
	SDL_Rect *boxes = (SDL_Rect *)alloca(sizeof(SDL_Rect) * n_x_boxes * n_y_boxes);
	uint32 nr_boxes = 0;

	// Lock surface, if required
	if (SDL_MUSTLOCK(drv->s))
		SDL_LockSurface(drv->s);

	// Update the surface from Mac screen
	const uint32 bytes_per_row = VIDEO_MODE_ROW_BYTES;
	const uint32 bytes_per_pixel = bytes_per_row / VIDEO_MODE_X;
	const uint32 dst_bytes_per_row = drv->s->pitch;
	if (compare_bands.size() != n_y_boxes || compare_bands_w != VIDEO_MODE_X) {
		compare_bands.assign(n_y_boxes, CompareBand{0, 0, 0});
		compare_bands_w = VIDEO_MODE_X;
		compare_pass = 0;
		whole = true;
	}
	if (++compare_pass == 0) {				// Wrapped round: start again
		compare_bands.assign(n_y_boxes, CompareBand{0, 0, 0});
		compare_pass = 1;
		whole = true;
	}
	for (uint32 y = 0; y < VIDEO_MODE_Y; y += N_PIXELS) {
		uint32 h = N_PIXELS;
		if (h > VIDEO_MODE_Y - y)
			h = VIDEO_MODE_Y - y;
		// The part of this band to look at: all of it, or where it changed of late
		CompareBand &band = compare_bands[y / N_PIXELS];
		const bool hot = band.changed && compare_pass - band.changed <= COMPARE_HOT_PASSES;
		if (!whole && !hot)
			continue;
		const uint32 bx0 = whole ? 0 : band.x0, bx1 = whole ? VIDEO_MODE_X : band.x1;
		const uint32 off = bx0 * bytes_per_pixel, len = (bx1 - bx0) * bytes_per_pixel;
		range += (uint64)len * h;
		// SheepRazor: most lines are unchanged from one refresh to the
		// next. One compare per whole line finds the changed lines of this
		// band, 1.4 to 2 times faster on a performance core than the
		// compares per box piece below (more on an efficiency core); those
		// then look only at the lines from the first changed one to the
		// last. The guest draws meanwhile, so the line found changed first
		// can be the same again by the time the last is looked for.
		uint32 j0 = y, j1 = y + h;
		while (j0 < j1 && memcmp(&the_buffer[j0 * bytes_per_row + off], &the_buffer_copy[j0 * bytes_per_row + off], len) == 0)
			j0++;
		if (j0 == j1)
			continue;
		while (j1 > j0 + 1 && memcmp(&the_buffer[(j1 - 1) * bytes_per_row + off], &the_buffer_copy[(j1 - 1) * bytes_per_row + off], len) == 0)
			j1--;
		uint32 cx0 = VIDEO_MODE_X, cx1 = 0;		// From the first box found changed to the end of the last
		for (uint32 x = bx0; x < bx1; x += N_PIXELS) {
			uint32 w = N_PIXELS;
			if (w > VIDEO_MODE_X - x)
				w = VIDEO_MODE_X - x;
			const int xs = w * bytes_per_pixel;
			const int xb = x * bytes_per_pixel;
			bool dirty = false;
			for (uint32 j = j0; j < j1; j++) {
				const uint32 yb = j * bytes_per_row;
				const uint32 dst_yb = j * dst_bytes_per_row;
				if (memcmp(&the_buffer[yb + xb], &the_buffer_copy[yb + xb], xs) != 0) {
					memcpy(&the_buffer_copy[yb + xb], &the_buffer[yb + xb], xs);
					if (blit) Screen_blit((uint8 *)drv->s->pixels + dst_yb + xb, the_buffer + yb + xb, xs);
					dirty = true;
					compare_copied += xs;
				}
			}
			if (dirty) {
				boxes[nr_boxes].x = x;
				boxes[nr_boxes].y = y;
				boxes[nr_boxes].w = w;
				boxes[nr_boxes].h = h;
				nr_boxes++;
				if (x < cx0)
					cx0 = x;
				cx1 = x + w;
			}
		}
		if (cx1 > cx0) {
			// A compare of the whole band sets where it is hot, taking in
			// where it was if it still is; one of the hot part leaves that
			if (whole) {
				band.x0 = hot ? std::min(band.x0, cx0) : cx0;
				band.x1 = hot ? std::max(band.x1, cx1) : cx1;
			}
			band.changed = compare_pass;
		}
	}
	if (frame_stats::enabled())
		frame_stats::compare_range.fetch_add(range, std::memory_order_relaxed);

	// Unlock surface, if required
	if (SDL_MUSTLOCK(drv->s))
		SDL_UnlockSurface(drv->s);

	// Refresh display
	if (nr_boxes)
		update_sdl_video(drv->s, nr_boxes, boxes);
	return nr_boxes != 0;
}


// We suggest the compiler to inline the next two functions so that it
// may specialise the code according to the current screen depth and
// display type. A clever compiler would do that job by itself though...

// NOTE: update_display_vosf is inlined too

static inline void possibly_quit_dga_mode()
{
	// Quit DGA mode if requested (something terrible has happened and we
	// want to give control back to the user)
	if (quit_full_screen) {
		quit_full_screen = false;
		delete drv;
		drv = NULL;
	}
}

static inline void possibly_ungrab_mouse()
{
	// Ungrab mouse if requested (something terrible has happened and we
	// want to give control back to the user)
	if (quit_full_screen) {
		quit_full_screen = false;
		if (drv)
			drv->ungrab_mouse();
	}
}

static inline void handle_palette_changes(void)
{
	LOCK_PALETTE;

	if (sdl_palette_changed) {
		sdl_palette_changed = false;
		drv->update_palette();
	}

	UNLOCK_PALETTE;
}

static void video_refresh_window_static(void);

static void video_refresh_dga(void)
{
	// Quit DGA mode if requested
	possibly_quit_dga_mode();
	video_refresh_window_static();
}

#ifdef ENABLE_VOSF
#if REAL_ADDRESSING || DIRECT_ADDRESSING
static void video_refresh_dga_vosf(void)
{
	// Quit DGA mode if requested
	possibly_quit_dga_mode();
	
	// Update display (VOSF variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= frame_skip) {
		tick_counter = 0;
		if (mainBuffer.dirty) {
			LOCK_VOSF;
			update_display_dga_vosf(drv);
			UNLOCK_VOSF;
		}
	}
}
#endif

static void video_refresh_window_vosf(void)
{
	// Ungrab mouse if requested
	possibly_ungrab_mouse();
	
	// Update display (VOSF variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= frame_skip) {
		tick_counter = 0;
		if (mainBuffer.dirty) {
			LOCK_VOSF;
			update_display_window_vosf(drv);
			UNLOCK_VOSF;
		}
	}
}
#endif // def ENABLE_VOSF

static void video_refresh_window_static(void)
{
	// Ungrab mouse if requested
	possibly_ungrab_mouse();

	// Update display (static variant)
	static uint32 tick_counter = 0;
	if (++tick_counter >= frame_skip) {
		// SheepRazor: not while OpenGL or RAVE writes a picture into the
		// frame, which the compare would find half written. A write takes
		// about a millisecond: wait for its end, for at most 4 ms, and then
		// leave the compare to the next refresh. Only waiting a refresh
		// each time, a program that writes in step with the refresh would
		// hold the compare back again and again. This is the redraw
		// thread; the writes are copy loops on the emulation thread that
		// take no lock, so nothing in them waits for this thread.
		if (frame_write_seq.load() & 1) {
			const uint64 t0 = GetTicks_usec(), until = t0 + 4000;
			while ((frame_write_seq.load() & 1) && GetTicks_usec() < until)
				Delay_usec(100);
			const uint64 waited = GetTicks_usec() - t0;
			if (frame_write_seq.load() & 1) {
				frame_stats::write_skip(waited);
				return;
			}
			frame_stats::write_wait(waited);
		}
		// SheepRazor: less often while the frame stays the same
		static QuietCompare quiet;
		if (!quiet.due())
			return;
		tick_counter = 0;
		bool changed = true;
		const VIDEO_MODE &mode = drv->mode;
		frame_stats::Timer stats_compare(frame_stats::COMPARE);
		const uint32 s0 = frame_write_seq;
		compare_copied = 0;
		// Every compare takes the whole frame while they are few (see
		// QuietCompare), and every compare_cold_every()th otherwise
		static uint32 partial = 0;
		const uint32 cold = compare_cold_every();
		const bool whole = quiet.slow() || ++partial >= cold;
		if (whole)
			partial = 0;
		if ((int)VIDEO_MODE_DEPTH >= VIDEO_DEPTH_8BIT)
			changed = update_display_static_bbox(drv, whole);
		else
			update_display_static(drv);
		frame_stats::compared(changed, stats_compare.t0, s0, frame_write_seq, compare_copied);
		quiet.result(changed);
	}
}


/*
 *  Thread for screen refresh, input handling etc.
 */

static void VideoRefreshInit(void)
{
	// TODO: set up specialised 8bpp VideoRefresh handlers ?
	if (display_type == DISPLAY_SCREEN) {
#if ENABLE_VOSF && (REAL_ADDRESSING || DIRECT_ADDRESSING)
		if (use_vosf)
			video_refresh = video_refresh_dga_vosf;
		else
#endif
			video_refresh = video_refresh_dga;
	}
	else {
#ifdef ENABLE_VOSF
		if (use_vosf)
			video_refresh = video_refresh_window_vosf;
		else
#endif
			video_refresh = video_refresh_window_static;
	}
}

// Games that read the mouse through InputSprocket put their own handler in
// place of the ADB mouse's, and it gets movement only while the mouse is
// grabbed. Grab it while such a handler is there and the window has the
// focus. Letting go with the hotkey holds until the window loses the focus
// or the game is gone. Other ways of letting go do not hold: a change of
// screen mode lets go as it rebuilds the driver, and the grab comes back on
// the new one. In seamless mode "the window" is any of ours: the game's
// own host window has the focus, seldom the overlay. The host cursor is
// hidden while grabbed there, as seamless mode has no cursor of the guest's
// own to draw; the game draws its own, if any. For that reason the hotkey
// grabs there only while such a handler is in place (hotkey_mouse_grab).
static void auto_mouse_grab(void)
{
	static bool auto_grabbed = false, was_replaced = false;
	uint32 system = 0;
	const bool replaced = ADBMouseHandlerReplaced(&system, true);	// Watch every refresh, to learn the system's handler
	if (replaced != was_replaced) {
		const uint32 adb_base = ReadMacInt32(0xcf8);
		fprintf(stderr, "Mouse: handler %08x %s (the system's is %08x)\n", ReadMacInt32(adb_base + 16),
			replaced ? "put in by a program that reads the mouse itself" : "is the system's again", system);
		was_replaced = replaced;
	}
	if (!drv || !sdl_window)		// SheepRazor: with hardcursor too; while grabbed the guest draws its cursor
		return;
	bool focus = (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
#ifdef ENABLE_SEAMLESS
	SDL_Window *const kf = seamless_mode ? SDL_GetKeyboardFocus() : NULL;
	if (seamless_mode)
		focus = kf != NULL;
#endif
	if (!replaced || !focus)
		mouse_let_go_by_hand = false;
	const bool want = replaced && focus && !mouse_let_go_by_hand;
#ifdef SHEEPSHAVER
	if (pointer_on_host_in_window()) {
		// SheepRazor: in window mode the guest shows a pointer that the host
		// draws (see grab_mouse); hidden by relative mode, it would not show
		// at all. Let go of any grab, by hand too; a program's grab comes
		// back when the guest hides its pointer again.
		if (mouse_grabbed) {
			drv->ungrab_mouse();
			fprintf(stderr, "Mouse: let go (the guest shows a pointer the host draws)\n");
		}
		auto_grabbed = false;
		host_arrow(false);		// The guest's pointer shows
		return;
	}
#endif
	if (want && !mouse_grabbed) {
		drv->grab_mouse();
		auto_grabbed = true;
		fprintf(stderr, "Mouse: grabbed for the program\n");
#ifdef ENABLE_SEAMLESS
		if (seamless_mode) {
			int w = 0, h = 0;
			if (kf)
				SDL_GetWindowSize(kf, &w, &h);
			const char *t = kf ? SDL_GetWindowTitle(kf) : NULL;
			seamless::DebugLog("mouse: grabbed for the program; focus in SDL window %u '%s' %dx%d%s",
				kf ? (unsigned)SDL_GetWindowID(kf) : 0, t ? t : "", w, h, kf == sdl_window ? " (the overlay)" : "");
		}
#endif
	} else if (want)
		auto_grabbed = true;		// Grabbed by hand while the program has the mouse: let go with it too
	else if (!want && auto_grabbed) {
		drv->ungrab_mouse();
		auto_grabbed = false;
		const char *why = !replaced ? "the program is gone" : !focus ? "the window lost the focus" : "by hand";
		fprintf(stderr, "Mouse: let go (%s)\n", why);
#ifdef ENABLE_SEAMLESS
		if (seamless_mode)
			seamless::DebugLog("mouse: let go (%s)", why);
#endif
	}
#ifdef SHEEPSHAVER
	host_arrow(!mouse_grabbed && mouse_let_go_by_hand && replaced);
#endif
}

static inline void do_video_refresh(void)
{
	frame_stats::Timer stats_refresh(frame_stats::REFRESH);
	frame_stats::report();

	// Handle SDL events
	uint64 stats_t = frame_stats::now();
	handle_events();
	frame_stats::add(frame_stats::EVENTS, stats_t);
	if (hotkey_grab_requested) {		// testctl's press of the hotkey
		hotkey_grab_requested = false;
		hotkey_mouse_grab();		// SheepRazor: with hardcursor too
	}
	auto_mouse_grab();

	// Update display
	video_refresh();


	// Set new palette if it was changed
	handle_palette_changes();
}

// This function is called on non-threaded platforms from a timer interrupt
void VideoRefresh(void)
{
	// We need to check redraw_thread_active to inhibit refreshed during
	// mode changes on non-threaded platforms
	if (!redraw_thread_active)
		return;

	// Process pending events and update display
	do_video_refresh();
}

const int VIDEO_REFRESH_HZ = 60;
const int VIDEO_REFRESH_DELAY = 1000000 / VIDEO_REFRESH_HZ;

#ifndef USE_CPU_EMUL_SERVICES
static int redraw_func(void *arg)
{
	uint64 start = GetTicks_usec();
	int64 ticks = 0;
	uint64 next = start + VIDEO_REFRESH_DELAY;

	while (!redraw_thread_cancel) {

		// Wait
#ifdef ENABLE_SEAMLESS
		const int refresh_delay = (seamless_fast_refresh && seamless_mode) ? 1000000 / 120 : VIDEO_REFRESH_DELAY;
#else
		const int refresh_delay = VIDEO_REFRESH_DELAY;
#endif
#ifdef SHEEPSHAVER
		if (vbl_wake_on()) {
			// A set time after VideoVBL's present (see vbl_wake_sem)
			if (SDL_WaitSemaphoreTimeout(vbl_wake_sem, VBL_WAKE_TIMEOUT)) {
				while (SDL_TryWaitSemaphore(vbl_wake_sem))
					;
				Delay_usec(VBL_WAKE_OFFSET);
			}
			next = GetTicks_usec();
		} else
#endif
		{
			next += refresh_delay;
			int32 delay = int32(next - GetTicks_usec());
			if (delay > 0)
				Delay_usec(delay);
			else if (delay < -refresh_delay)
				next = GetTicks_usec();
		}
		ticks++;

		// Pause if requested (during video mode switches)
		if (thread_stop_req) {
			thread_stop_ack = true;
			continue;
		}

		// Process pending events and update display
		do_video_refresh();
#ifdef ENABLE_SEAMLESS
		// Have what changed presented now and not at the guest's next tick.
		// SheepRazor: only when something changed, or host input came in
		// (the interrupt also has host events read sooner). Otherwise it
		// would only wake the emulation thread, 120 times a second.
		if (seamless_fast_refresh && seamless_mode) {
			SDL_LockMutex(sdl_update_video_mutex);
			const bool changed = !SDL_RectEmpty(&sdl_update_video_rect);
			SDL_UnlockMutex(sdl_update_video_mutex);
			static int last_input = 0;
			const int input = SDL_GetAtomicInt(&host_input_count);
			const bool active = input != last_input;
			last_input = input;
			if (changed || active) {
				seamless_present_pending = true;
				TriggerInterrupt();
			}
		}
#endif
	}

#if DEBUG
	uint64 end = GetTicks_usec();
	D(bug("%lld refreshes in %lld usec = %f refreshes/sec\n", ticks, end - start, ticks * 1000000.0 / (end - start)));
#endif
	return 0;
}
#endif


/*
 *  Record dirty area from NQD
 */

#ifdef SHEEPSHAVER
void video_set_dirty_area(int x, int y, int w, int h)
{
#ifdef ENABLE_VOSF
	const VIDEO_MODE &mode = drv->mode;
	const unsigned screen_width = VIDEO_MODE_X;
	const unsigned screen_height = VIDEO_MODE_Y;
	const unsigned bytes_per_row = VIDEO_MODE_ROW_BYTES;

	if (use_vosf) {
		vosf_set_dirty_area(x, y, w, h, screen_width, screen_height, bytes_per_row);
		return;
	}
#endif

	// XXX handle dirty bounding boxes for non-VOSF modes
}
#endif

#endif	// ends: SDL version check
