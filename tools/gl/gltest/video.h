// Stands in for the emulator's video.h in gltest
#ifndef VIDEO_H
#define VIDEO_H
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
#endif
