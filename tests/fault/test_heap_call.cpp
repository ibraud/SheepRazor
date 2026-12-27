// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// heap_call.h: which of the emulator's calls into the guest's Memory
// Manager are reported (GuestHeapCall, macos_util.cpp), and which of
// them get a line. Built and run by run.sh.
#include "heap_call.h"
#include <stdio.h>

static int fails = 0;
#define T(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static heap_call_state plain()
{
	heap_call_state s;
	s.at_irq = false;
	s.interrupt_depth = 0;
	s.context_kept = false;
	s.in_emul_op = false;
	s.r25 = 0;
	s.start_up = false;
	return s;
}

static uint32_t why(const heap_call_state &s, uint32_t &level)
{
	return heap_call_reasons(s, level);
}

int main()
{
	uint32_t level = 99;
	heap_call_state s = plain();

	// Task code: nothing to say
	T(why(s, level) == 0 && level == 0);
	s.in_emul_op = true;
	s.r25 = 0x2000;
	T(why(s, level) == 0 && level == 0);

	// An EmulOp with the 68k at a level above 0: possible
	for (uint32_t l = 1; l <= 7; l++) {
		s.r25 = 0x2000 | l;
		T(why(s, level) == HEAP_68K_LEVEL && level == l);
	}
	s.r25 = 0x2701;
	T(why(s, level) == HEAP_68K_LEVEL && level == 1);

	// In native code r25 is what the last EmulOp left: not a reason
	s.in_emul_op = false;
	s.r25 = 0x2707;
	T(why(s, level) == 0 && level == 0);

	// The ROM start code's Name Registry call: its level is not a reason
	s = plain();
	s.in_emul_op = true;
	s.r25 = 0x2707;
	s.start_up = true;
	T(why(s, level) == 0 && level == 7);

	// ... and as soon as that EmulOp has ended, the same call is again
	s.start_up = false;
	T(why(s, level) == HEAP_68K_LEVEL && level == 7);

	// The definite reasons count anywhere, inside the start-up EmulOp too
	heap_call_state d = plain();
	d.at_irq = true;
	T(why(d, level) == HEAP_AT_IRQ);
	d = plain();
	d.interrupt_depth = 1;
	T(why(d, level) == HEAP_IN_INTERRUPT);
	d.interrupt_depth = 3;
	T(why(d, level) == HEAP_IN_INTERRUPT);
	d.interrupt_depth = -1;
	T(why(d, level) == 0);
	d = plain();
	d.context_kept = true;
	T(why(d, level) == HEAP_CONTEXT_KEPT);
	d = plain();
	d.at_irq = true;
	d.interrupt_depth = 1;
	d.context_kept = true;
	d.in_emul_op = true;
	d.r25 = 0x2701;
	T(why(d, level) == (HEAP_DEFINITE | HEAP_68K_LEVEL) && level == 1);
	d.start_up = true;
	T(why(d, level) == HEAP_DEFINITE && level == 1);
	d = plain();
	d.interrupt_depth = 1;
	d.in_emul_op = true;
	d.r25 = 0x2707;
	d.start_up = true;
	T(why(d, level) == HEAP_IN_INTERRUPT && level == 7);
	T((HEAP_68K_LEVEL & HEAP_DEFINITE) == 0);

	// Lines at a caller's 1st, 2nd, 4th, 8th... call
	unsigned lines = 0;
	for (uint32_t n = 1; n <= 1024; n++)
		if (heap_call_logged(n, HEAP_68K_LEVEL, false))
			lines++;
	T(lines == 11);
	T(heap_call_logged(1, HEAP_68K_LEVEL, false));
	T(heap_call_logged(2, HEAP_68K_LEVEL, false));
	T(!heap_call_logged(3, HEAP_68K_LEVEL, false));
	T(heap_call_logged(4, HEAP_68K_LEVEL, false));
	T(!heap_call_logged(7, HEAP_68K_LEVEL, false));

	// In strict mode a definite one always gets its line; a possible one
	// keeps the rule
	T(heap_call_logged(3, HEAP_AT_IRQ, true));
	T(heap_call_logged(7, HEAP_IN_INTERRUPT | HEAP_68K_LEVEL, true));
	T(!heap_call_logged(3, HEAP_AT_IRQ, false));
	T(!heap_call_logged(3, HEAP_68K_LEVEL, true));

	if (fails == 0)
		printf("heap_call.h: all passed\n");
	return fails == 0 ? 0 : 1;
}
