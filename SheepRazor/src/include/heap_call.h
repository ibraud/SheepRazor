/*
 *  heap_call.h - why a call of the emulator's into the guest's Memory
 *                Manager may meet that Memory Manager in the middle of
 *                a call, and which such calls get a line
 *                (GuestHeapCall, macos_util.cpp)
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
 */

#ifndef HEAP_CALL_H
#define HEAP_CALL_H

#include <stdint.h>

enum {
	HEAP_AT_IRQ = 1,			// in the emulator's interrupt work (EMUL_OP_IRQ)
	HEAP_IN_INTERRUPT = 2,		// inside an interrupt the CPU glue took from native code or an EmulOp
	HEAP_CONTEXT_KEPT = 4,		// the pseudo-kernel keeps a native context an interrupt ended
	HEAP_DEFINITE = 7,
	HEAP_68K_LEVEL = 8			// in an EmulOp with the 68k's interrupt mask above 0
};

// What the guest was doing when the emulator called its Memory Manager
struct heap_call_state {
	bool at_irq;				// EmulOpAtInterrupt()
	int interrupt_depth;		// GuestInterruptDepth()
	bool context_kept;			// the pseudo-kernel's context_kept()
	bool in_emul_op;			// XLM_RUN_MODE is MODE_EMUL_OP
	uint32_t r25;				// XLM_68K_R25: the 68k's SR, low bits the level
	bool start_up;				// inside the EmulOp at the ROM start code's Name Registry call
};

/*
 *  The reasons (HEAP_*) the call may come while the guest's Memory
 *  Manager is in the middle of one of its own, 0 if none; level gets the
 *  68k's interrupt level in an EmulOp, else 0. In native code the 68k's
 *  r25 is the value the last EmulOp left, so the level counts only in an
 *  EmulOp.
 *
 *  The EmulOp put over the ROM start code's own _NameRegistry call
 *  (OP_NAME_REGISTRY) runs at level 7, which the start code set: no
 *  interrupt is taken there (an EmulOp at a level above 0 takes no 68k
 *  interrupt, and the 68k code it runs keeps the level), and the ROM's
 *  own call, which allocates, comes at the same place. Its level is not
 *  a reason. The definite reasons count there as anywhere.
 */
static inline uint32_t heap_call_reasons(const heap_call_state &s, uint32_t &level)
{
	uint32_t why = 0;
	if (s.at_irq)
		why |= HEAP_AT_IRQ;
	if (s.interrupt_depth > 0)
		why |= HEAP_IN_INTERRUPT;
	if (s.context_kept)
		why |= HEAP_CONTEXT_KEPT;
	level = 0;
	if (s.in_emul_op) {
		level = s.r25 & 7;
		if (level != 0 && !s.start_up)
			why |= HEAP_68K_LEVEL;
	}
	return why;
}

// A caller's count-th call with one set of reasons gets a line at the
// 1st, 2nd, 4th, 8th...; in strict mode a definite one always does
static inline bool heap_call_logged(uint32_t count, uint32_t why, bool strict)
{
	return (count & (count - 1)) == 0 || (strict && (why & HEAP_DEFINITE));
}

#endif
