// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Stands in for the emulator's video.h in tests/rave
#ifndef VIDEO_H
#define VIDEO_H
enum { APPLE_16_BIT = 0x84, APPLE_32_BIT = 0x85 };
struct VideoInfo {
	int	viType;
	uint32 viRowBytes;
	uint16 viXsize, viYsize;
	uint32 viAppleMode;
	uint32 viAppleID;
};
extern VideoInfo VModes[];
extern uint32 screen_base;
extern int cur_mode;
extern int frame_writes;			// How often a picture was written into the frame
static inline void VideoFrameWriteBegin(void) { frame_writes++; }
static inline void VideoFrameWriteEnd(uint64) {}
static inline uint64 VideoStatsNow(void) { return 0; }
#endif
