/*
 *  test_pk_tick.cpp - the 60 Hz tick: who runs the handler, when the ROM's
 *                     Time Manager task is stopped and resumed (pk_tick.h)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  A model of the emulator's clocks, in microseconds: the host tick (16625 us)
 *  and the ROM's task, which primes itself for 16626 us as it runs, is run by
 *  the Time Manager's timer thread at its due time plus a random latency, and
 *  is stopped during a gate. The model uses the same functions as the
 *  emulator (pk_tick_holds, pk_tick_late), and mirrors PrimeTime's schedule
 *  (from the last due time, or from now when the entry was cleared).
 *
 *  Each handler run is counted. The checks: no stall (the longest gap between
 *  runs), no double count within half a tick in normal running, the count
 *  against the ideal, and what a stop and a resume cost. With
 *  -DPK_TICK_MUTANT_GRACE=1000000 the hold lasts a second, as it did before;
 *  the stall check must then fail.
 */

#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "pk_tick.h"

#ifdef PK_TICK_MUTANT_GRACE
#define GRACE ((uint64_t)PK_TICK_MUTANT_GRACE)
#else
#define GRACE ((uint64_t)PK_TICK_GRACE_US)
#endif

static const uint64_t HOST = 16625;		// the host tick
static const uint64_t PRIME = 16626;	// the ROM task's priming
static const uint64_t LAT_MAX = 1500;	// timer latency: uniform 0 to LAT_MAX

static uint32_t rng = 1;
static uint64_t rnd(uint64_t n) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) % n; }

struct Run { uint64_t t; int src; };	// src: 0 the task, 1 the host tick

// Runs the model for `total` us. The task is stopped from gate0 to gate1
// (gate1 == 0: until the end). Returns the handler runs.
static std::vector<Run> simulate(uint64_t total, uint64_t gate0, uint64_t gate1)
{
	const uint64_t t0 = 1000000;
	std::vector<Run> runs;
	uint64_t est = 0;				// pk_tick_due: the hold's estimate of the due time
	uint64_t sched = 0;				// the Time Manager's wakeup for the task
	bool primed = false;			// tmWakeUp set
	uint64_t run_at = t0 + rnd(LAT_MAX);
	uint64_t next_via = t0 + HOST;

	for (uint64_t now = t0; now < t0 + total; now += 50) {
		bool gated = gate0 && now >= gate0 && (gate1 == 0 || now < gate1);
		// The timer thread runs the task when it is due (and not stopped)
		if (!gated && now >= run_at) {
			runs.push_back({now, 0});
			if (pk_tick_late(now, est, GRACE))
				primed = false;			// PkNotePrimeTime clears tmWakeUp
			sched = primed ? sched + PRIME : now + PRIME;
			primed = true;
			est = now + PRIME;
			run_at = sched + rnd(LAT_MAX);
		}
		// The host tick: the handler runs unless the task is due
		while (now >= next_via) {
			if (!pk_tick_holds(next_via, est, GRACE))
				runs.push_back({next_via, 1});
			next_via += HOST;
		}
	}
	return runs;
}

static const int IDEAL = 60 * 1000000 / HOST;	// runs in 60 s at the host tick's rate

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

// Longest gap between runs in [a, b), and the runs in it
static uint64_t max_gap(const std::vector<Run> &r, uint64_t a, uint64_t b)
{
	uint64_t gap = 0, prev = a;
	for (size_t i = 0; i < r.size(); i++) {
		if (r[i].t < a || r[i].t >= b) continue;
		if (r[i].t - prev > gap) gap = r[i].t - prev;
		prev = r[i].t;
	}
	return gap;
}

static int count_in(const std::vector<Run> &r, uint64_t a, uint64_t b)
{
	int n = 0;
	for (size_t i = 0; i < r.size(); i++) if (r[i].t >= a && r[i].t < b) n++;
	return n;
}

// Pairs of runs closer than half a tick
static int doubles_in(const std::vector<Run> &r, uint64_t a, uint64_t b)
{
	int n = 0;
	for (size_t i = 1; i < r.size(); i++)
		if (r[i].t >= a && r[i].t < b && r[i].t - r[i-1].t < HOST / 2) n++;
	return n;
}

int main()
{
	const uint64_t S = 1000000;
	// 0. PrimeTime's units: the tick task primes with -16626 (microseconds)
	CHECK(pk_tick_delay_us(-16626) == 16626, "-16626 is %llu us", (unsigned long long)pk_tick_delay_us(-16626));
	CHECK(pk_tick_delay_us(5) == 5000, "5 is %llu us", (unsigned long long)pk_tick_delay_us(5));
	CHECK(pk_tick_delay_us(0) == 0, "0 is not zero");
	// 1. Task running all the time, 60 s: one run per tick, none doubled
	{
		std::vector<Run> r = simulate(60 * S, 0, 0);
		int n = count_in(r, 1000000, 61 * S);
		int task = 0, via = 0;
		for (size_t i = 0; i < r.size(); i++) (r[i].src ? via : task)++;
		printf("running: %d runs in 60 s (task %d, host tick %d), longest gap %llu us, doubles %d\n",
		       n, task, via, (unsigned long long)max_gap(r, 1000000, 61 * S), doubles_in(r, 1000000, 61 * S));
		CHECK(n >= IDEAL - 3 && n <= IDEAL + 3, "running count %d, want %d +- 3", n, IDEAL);
		CHECK(via == 0, "host tick ran the handler %d times while the task runs", via);
		CHECK(doubles_in(r, 1000000, 61 * S) == 0, "doubled runs while running");
		CHECK(max_gap(r, 1000000, 61 * S) < HOST + LAT_MAX + 1000, "gap while running");
	}
	// 2. Task stopped from 10 s and never resumed
	{
		std::vector<Run> r = simulate(60 * S, 10 * S, 0);
		uint64_t gap = max_gap(r, 10 * S, 61 * S);
		int n = count_in(r, 1000000, 61 * S);
		printf("stopped at 10 s: %d runs in 60 s, longest gap %llu us\n",
		       n, (unsigned long long)gap);
		CHECK(gap < 40000, "stall of %llu us after the task stopped", (unsigned long long)gap);
		CHECK(n >= IDEAL - 3, "%d runs with the task stopped at 10 s, ideal %d", n, IDEAL);
	}
	// 3. Stopped from 10 s to 20 s, then resumed
	{
		std::vector<Run> r = simulate(60 * S, 10 * S, 20 * S);
		uint64_t gap = max_gap(r, 10 * S, 21 * S);
		int n = count_in(r, 1000000, 61 * S);
		int dbl = doubles_in(r, 1000000, 61 * S);
		printf("stopped 10-20 s: %d runs in 60 s, longest gap %llu us, doubled runs %d\n",
		       n, (unsigned long long)gap, dbl);
		CHECK(gap < 40000, "stall of %llu us in the gate", (unsigned long long)gap);
		CHECK(dbl <= 2, "%d doubled runs at the stop and the resume", dbl);
		CHECK(n >= IDEAL - 3 && n <= IDEAL + 3, "count %d after a stop and a resume, ideal %d", n, IDEAL);
	}
	printf(failures ? "tick: FAILED (%d)\n" : "tick: all checks passed\n", failures);
	return failures ? 1 : 0;
}
