// Stands in for the emulator's prefs.h when rave_gpu.cpp is built into gputest
#ifndef PREFS_H
#define PREFS_H
static inline bool PrefsFindBool(const char *) { return true; }
#endif
