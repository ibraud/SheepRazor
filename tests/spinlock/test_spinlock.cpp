/*
 *  test_spinlock.cpp - sysdeps.h's spinlock under two threads
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  The emulation thread sets and clears bits of the CPU's special flags
 *  (spcflags.hpp) while the tick, timer and audio threads set others, each
 *  under the flags' spinlock (sysdeps.h). An unlock that the compiler
 *  moves in front of the stores made under the lock lets one thread undo
 *  another's change: GCC did that with "*lock = 0" on x86, and a lost
 *  SPCFLAG_JIT_EXEC_RETURN left the dyngen JIT running code that had just
 *  been invalidated (Mac OS 9.2.2 stalled as the Finder started, in about
 *  1 start in 25 on Linux x86-64).
 *
 *  Two threads run two checks, as fast as they can:
 *  - each owns one bit of a basic_spcflags: it sets it, checks that it is
 *    set, clears it and checks that it is clear. A bit found wrong is the
 *    other thread's stale store;
 *  - both add 1 to four counters under one lock. The counters are in
 *    cache lines of their own, so a store that comes after the unlock is
 *    late by a cache miss, long enough for the other thread to read the
 *    old count. Every counter must end at the number of rounds.
 *  On a host with one CPU the test finds little.
 *
 *  Build and run: tests/spinlock/run.sh
 */

#include "sysdeps.h"
#include "spcflags.hpp"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

static basic_spcflags flags;
static volatile int stop;

const int COUNTERS = 4;
struct padded {
	unsigned long long n;
	char pad[256 - sizeof(unsigned long long)];
};
static struct {
	char before[256];
	spinlock_t lock;
	char after[256];
	padded c[COUNTERS];
} shared;

struct worker {
	uint32 bit;
	unsigned long long rounds, lost;
};

// The flags as they are in memory now: without this the compiler takes a
// bit it has just set to be set
static inline bool now(uint32 bit)
{
	__asm__ __volatile__("" : : : "memory");
	return flags.test(bit);
}

static void *run(void *arg)
{
	worker *w = (worker *)arg;
	const uint32 bit = w->bit;
	unsigned long long rounds = 0, lost = 0;
	while (!stop) {
		for (int i = 0; i < 1000; i++) {
			flags.set(bit);
			if (!now(bit))
				lost++;
			flags.clear(bit);
			if (now(bit))
				lost++;

			spin_lock(&shared.lock);
			shared.c[0].n++;
			shared.c[1].n++;
			shared.c[2].n++;
			shared.c[3].n++;
			spin_unlock(&shared.lock);
		}
		rounds += 1000;
	}
	w->rounds = rounds;
	w->lost = lost;
	return NULL;
}

int main(int argc, char **argv)
{
	const int ms = argc > 1 ? atoi(argv[1]) : 1500;
#ifndef HAVE_SPINLOCKS
	printf("spinlock: this host has no spinlocks in sysdeps.h\n");
	return 1;
#endif
	shared.lock = SPIN_LOCK_UNLOCKED;
	worker w[2] = { { SPCFLAG_CPU_TRIGGER_INTERRUPT, 0, 0 }, { SPCFLAG_JIT_EXEC_RETURN, 0, 0 } };
	pthread_t t[2];
	for (int i = 0; i < 2; i++)
		if (pthread_create(&t[i], NULL, run, &w[i]) != 0) {
			printf("spinlock: cannot start a thread\n");
			return 1;
		}
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
	stop = 1;
	for (int i = 0; i < 2; i++)
		pthread_join(t[i], NULL);

	const unsigned long long rounds = w[0].rounds + w[1].rounds;
	unsigned long long lost = w[0].lost + w[1].lost, short_by = 0;
	for (int i = 0; i < COUNTERS; i++)
		short_by += rounds - shared.c[i].n;
	printf("spinlock: %llu and %llu rounds; flags: %llu lost updates; counters: %llu short of %llu\n",
		w[0].rounds, w[1].rounds, lost, short_by, rounds * COUNTERS);
	if (w[0].rounds == 0 || w[1].rounds == 0) {
		printf("spinlock: a thread did not run\n");
		return 1;
	}
	if (lost != 0 || short_by != 0 || flags.get() != 0) {
		printf("spinlock: FAIL\n");
		return 1;
	}
	printf("spinlock: ok\n");
	return 0;
}
