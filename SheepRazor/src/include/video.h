/*
 *  video.h - Video/graphics emulation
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

#ifndef VIDEO_H
#define VIDEO_H

#include "sysdeps.h"

extern bool VideoActivated(void);
extern bool VideoSnapshot(int xsize, int ysize, uint8 *p);

extern int16 VideoDoDriverIO(uint32 spaceID, uint32 commandID, uint32 commandContents, uint32 commandCode, uint32 commandKind);

// System specific and internal functions/data
struct VideoInfo {
	int	viType;				// Screen/Window
	uint32 viRowBytes;		// width of each row in memory
	uint16 viXsize,viYsize;	// Window
	uint32 viAppleMode;		// Screen Color Depth
	uint32 viAppleID;		// Screen DisplayID
};

extern struct VideoInfo VModes[];	// List of available video modes

enum {	// viAppleMode
	APPLE_1_BIT = 0x80,
	APPLE_2_BIT,
	APPLE_4_BIT,
	APPLE_8_BIT,
	APPLE_16_BIT,
	APPLE_32_BIT
};

// 1, 2, 4 and 8 bit depths use a color palette
inline bool IsDirectMode(int mode)
{
	return mode == APPLE_16_BIT || mode == APPLE_32_BIT;
}

// Return the depth code that corresponds to the specified bits-per-pixel value
inline int DepthModeForPixelDepth(int depth)
{
	switch (depth) {
	case 1: return APPLE_1_BIT;
	case 2: return APPLE_2_BIT;
	case 4: return APPLE_4_BIT;
	case 8: return APPLE_8_BIT;
	case 15: case 16: return APPLE_16_BIT;
	case 24: case 32: return APPLE_32_BIT;
	default: return APPLE_1_BIT;
	}
}

// Return a bytes-per-row value (assuming enough bytes to fit the bits but no further padding) for the specified depth and pixel width
inline uint32 TrivialBytesPerRow(uint32 width, int mode)
{
	switch (mode) {
	case APPLE_1_BIT: return (width + 7) / 8;
	case APPLE_2_BIT: return (width + 3) / 4;
	case APPLE_4_BIT: return (width + 1) / 2;
	case APPLE_8_BIT: return width;
	case APPLE_16_BIT: return width * 2;
	case APPLE_32_BIT: return width * 4;
	default: return width;
	}
}

enum {	// viAppleID
	APPLE_640x480 = 0x81,
	APPLE_W_640x480,
	APPLE_800x600,
	APPLE_W_800x600,
	APPLE_1024x768,
	APPLE_1152x768,
	APPLE_1152x900,
	APPLE_1280x1024,
	APPLE_1600x1200,
	APPLE_CUSTOM,
	APPLE_CUSTOM2,					// Takes turns with APPLE_CUSTOM when the host display changes size
	APPLE_ID_MIN = APPLE_640x480,
	APPLE_ID_MAX = APPLE_CUSTOM2
};

enum {	// Display type
	DIS_INVALID,
	DIS_SCREEN,
	DIS_WINDOW,
	DIS_CHROMAKEY
};

extern bool video_activated;		// Flag: video display activated, mouse and keyboard data valid
extern uint32 screen_base;			// Frame buffer base address
extern int cur_mode;					// Number of current video mode (index in VModes array)
extern int display_type;			// Current display type (see above)
extern rgb_color mac_pal[256];
extern rgb_color mac_gamma[256];
extern bool video_gamma_shown;		// SheepRazor: the host shows the frame through mac_gamma (prefs item "gamma", SDL 3)
extern uint8 remap_mac_be[256];
extern uint8 MacCursor[68];

// SheepRazor: the guest's cursor as the host should show it. The driver
// fills it when the cursor has its hot spot, at the first time the guest
// shows it after setting it; width 0 means no cursor for the host to show
// (none set, or the last one set was declined and QuickDraw draws it).
// MacCursor keeps the 16 x 16 black-and-white form for the older back ends.
const int VIDEO_CURSOR_MAX = 32;	// Larger cursors are declined
struct video_cursor {
	uint32 serial;			// Counts the cursors the guest sets, as CURSOR_LOG numbers them
	int width, height;
	int hot_x, hot_y;
	int inverted;			// Pixels meant to invert the screen behind them; shown black
	uint32 argb[VIDEO_CURSOR_MAX * VIDEO_CURSOR_MAX];	// 0xAARRGGBB, rows of width pixels; alpha 0 or 255
};
extern video_cursor MacCursorImage;

// What the back end does with the guest's cursor. 0, the default, is
// upstream's behaviour: 16 x 16 black-and-white cursors only, video_set_cursor()
// called only while video_can_change_cursor().
enum {
	VIDEO_CURSOR_COLOR = 1,		// Shows MacCursorImage, colour cursors too, and follows every change of it and of cursorVisible
	VIDEO_CURSOR_EXACT = 2		// Declines cursors with inverting pixels, which the host cannot draw, and blank ones; QuickDraw draws them
};
extern uint32 video_cursor_caps;
extern volatile bool video_cursor_hidden;	// The host hides its pointer now (mouse grabbed): in window mode, decline every cursor
extern volatile bool video_cursor_on_host;	// The guest shows a pointer the host draws: in window mode, no grab now, as relative mode would hide it

extern void CursorLog(const char *fmt, ...);	// CURSOR_LOG=file

struct VidLocals{
	uint16	saveMode;
	uint32	saveData;
	uint16	savePage;
	uint32	saveBaseAddr;
	uint32	gammaTable;			// Mac address of gamma tble
	uint32	maxGammaTableSize;	// Biggest gamma table allocated
	uint32	saveVidParms;
	bool	luminanceMapping;	// Luminance mapping on/off
	bool	cursorHardware;		// True if using hardware cursor
	int32	cursorX;			// Hardware cursor state
	int32	cursorY;
	uint32	cursorVisible;
	uint32	cursorSet;
	bool	cursorHotFlag;
	uint8	cursorHotX;
	uint8	cursorHotY;
	uint32	vslServiceID;		// VSL interrupt service ID
	bool	interruptsEnabled;	// VBL interrupts on/off
	uint32	regEntryID;			// Mac address of the service owner
};

extern VidLocals *private_data;	// Pointer to driver local variables (there is only one display, so this is ok)

extern bool VideoInit(void);
extern void VideoExit(void);
extern void VideoVBL(void);
extern void VideoInstallAccel(void);
extern void VideoQuitFullScreen(void);

extern void video_set_palette(void);
extern void video_set_gamma(int n_colors);

// A routine to call, on the emulation thread, each time the guest gives
// the main display a gamma table (after mac_gamma holds it). One listener:
// OpenGL's, which puts its pictures through the ramp (main.cpp sets it).
typedef void (*VideoGammaListener)(void);
extern void VideoSetGammaListener(VideoGammaListener listener);
extern void video_set_cursor(void);
extern bool video_can_change_cursor(void);
extern bool VideoCursorShown(void);			// The guest shows its cursor on one display or another
extern int VideoCursorShownOn(int index);	// On display 'index' (0 the first): 1, 0, or -1 for none
extern uint32 video_extra_start, video_extra_end;	// The other displays' frame buffers lie between (0 until there are any)
extern int16 video_mode_change(VidLocals *csSave, uint32 ParamPtr);
extern void video_set_dirty_area(int x, int y, int w, int h);

// SheepRazor: the host writes a picture into the guest frame (OpenGL,
// RAVE), and the SS_FRAME_STATS timers: 'since' is what VideoStatsNow()
// gave before. The SDL 3 video driver has them; elsewhere they do nothing.
#if defined(USE_SDL_VIDEO) && defined(USE_SDL3)
extern void VideoFrameWriteBegin(void);
extern void VideoFrameWriteEnd(uint64 since);
extern uint64 VideoStatsNow(void);
extern void VideoStatsGLRead(uint64 since);
extern void VideoStatsPump(uint64 since);
#else
static inline void VideoFrameWriteBegin(void) {}
static inline void VideoFrameWriteEnd(uint64) {}
static inline uint64 VideoStatsNow(void) { return 0; }
static inline void VideoStatsGLRead(uint64) {}
static inline void VideoStatsPump(uint64) {}
#endif

// SheepRazor: what video.cpp and the emulation loop ask the host's video
// code (video_sdl3.cpp; video.cpp has the answers of the other hosts).
// Screen sizes: a host display's new size, for the guest to switch to
// (false: not possible now); the ID of the resolution that is the host
// display's size in seamless mode (0: none); whether smaller sizes are
// held back from the guest's list, and whether a size's ID is.
extern bool video_new_display_size(int w, int h);
extern uint32 video_display_size_id(void);
extern bool video_has_held_sizes(void);
extern bool video_mode_held(uint32 id);
// Called on the emulation thread whenever it handles an interrupt: if the
// redraw thread asked for it, what changed is put on the host now. Returns
// whether it had been asked to.
extern bool VideoHostPresentPending(void);

// SheepRazor: the depth Icon Services draws an icon at (see video.cpp)
extern int16 IconDrawDepth(int16 depth, uint32 cur_gdh, uint32 port, uint32 rect);

extern int16 VSLDoInterruptService(uint32 arg1);
extern void NQDMisc(uint32 arg1, uintptr arg2);

// Native QuickDraw acceleration callbacks
extern bool NQD_sync_hook(uint32);
extern bool NQD_bitblt_hook(uint32);
extern bool NQD_fillrect_hook(uint32);
extern bool NQD_unknown_hook(uint32);
extern bool NQD_op_hook(uint32, int op);
extern void NQD_bitblt(uint32);
extern void NQD_invrect(uint32);
extern void NQD_fillrect(uint32);

extern bool keyfile_valid;

#endif
