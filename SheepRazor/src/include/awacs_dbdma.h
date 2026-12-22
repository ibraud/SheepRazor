/*
 *  awacs_dbdma.h - the built-in sound hardware of the NewWorld machine
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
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

#ifndef AWACS_DBDMA_H
#define AWACS_DBDMA_H

#include "core_hooks.h"

/*
 *  An AWACS sound chip and the DBDMA channel that feeds it, for guests on
 *  the pseudo-kernel (Mac OS 9.1 to 9.2.2). Their own sound output drives
 *  the chip through its registers; nothing of it reaches audio.cpp.
 *  Everything here is idle unless AwacsDbdmaStart() succeeded.
 */

// The host's side: where the chip's samples go. 'put' takes 16-bit
// big-endian stereo frames at 'rate' frames a second; 'queued_ms' says how
// much of what it was given has not been played yet. Set by the audio
// back end once its output is open, cleared (NULL, NULL) when it closes.
typedef void (*awacs_put_fn)(const uint8 *data, int bytes, int rate);
typedef int (*awacs_queued_ms_fn)(void);
extern void AwacsDbdmaSetHost(awacs_put_fn put, awacs_queued_ms_fn queued_ms);

// How loud the guest set the chip's output, 0 to 256, for the back end's mix
extern int AwacsDbdmaVolume(void);

// From the Name Registry patch, on the emulation thread, with the mac-io
// area mapped: puts the registers into their reset state and starts the
// DMA engine. False when there is no host output (nosound, no back end),
// and then the guest gets no sound nodes. Called again when the guest
// restarts.
extern bool AwacsDbdmaStart(void);

// The registers' addresses for the davbus node's "AAPL,address" property,
// and the interrupt set and its members for "driver-ist"
enum { AWACS_ADDRESSES = NEWWORLD_SOUND_ADDRESSES, AWACS_INTERRUPTS = NEWWORLD_SOUND_INTERRUPTS };
extern uint32 AwacsDbdmaAddress(int n);		// 0: chip, 1: DMA out, 2: DMA in
extern uint32 AwacsDbdmaInterruptSet(void);
extern uint32 AwacsDbdmaInterruptMember(int n);	// 0: chip, 1: DMA out, 2: DMA in

// A DMA interrupt waits for the guest (emul_op.cpp, level 1 interrupt)
extern bool AwacsDbdmaIrqPending(void);

// Calls the guest's handler for it (NATIVE_AWACS_IRQ)
extern void AwacsDbdmaInterrupt(void);

// Stops the engine's thread; at exit
extern void AwacsDbdmaExit(void);

#endif
