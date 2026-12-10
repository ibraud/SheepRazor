// Stands in for the emulator's thunks.h in gltest
#ifndef THUNKS_H
#define THUNKS_H
enum { NATIVE_OPENGL = 1 };
static inline uint32 NativeOpcode(int n) { return 0x18000000 | n; }
namespace SheepMem {
uint32 Reserve(uint32 size);
uint32 ReserveProc(uint32 size);
}
#endif
