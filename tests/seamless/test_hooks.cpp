/*
 *  test_hooks.cpp - Check what the guest hooks decide without the guest
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  When the hooks go in (InstallWait), when an application's process is
 *  asked for (LayerProcesses) and how long the front application may sleep
 *  (SleepLimit). Run through tests/seamless/run.sh.
 */

#include "../../SheepRazor/src/seamless/seamless_hooks.h"

#include <stdio.h>

using namespace seamless;

static int fails = 0, checks = 0;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		printf("FAILED: %s\n", what);
		fails++;
	}
}

static void test_install_wait(void)
{
	{
		// Windows up from the start: ten seconds
		InstallWait w;
		int at = 0;
		for (int t = 1; t <= 10000 && !at; t++)
			if (w.Tick(true))
				at = t;
		check(at == 600, "windows up all the time: after 600 ticks");
		check(w.Windows() == 600 && w.Readable() == 600, "the counts at that tick");
		check(w.Tick(true), "and it stays over while they stay");
	}
	{
		// The windows' ten seconds start again whenever there is none
		InstallWait w;
		int at = 0;
		for (int t = 1; t <= 10000 && !at; t++)
			if (w.Tick(t % 500 != 0))
				at = t;
		check(at == 7200, "windows gone every 500 ticks: only after two minutes");
	}
	{
		InstallWait w;
		for (int t = 0; t < 599; t++)
			w.Tick(true);
		check(!w.Tick(false) && w.Windows() == 0, "599 ticks, then no window: not yet, and the count starts again");
		int at = 0;
		for (int t = 1; t <= 1000 && !at; t++)
			if (w.Tick(true))
				at = t;
		check(at == 600, "then ten seconds more");
	}
	{
		// No window at all: two minutes
		InstallWait w;
		int at = 0;
		for (int t = 1; t <= 10000 && !at; t++)
			if (w.Tick(false))
				at = t;
		check(at == 7200, "no window: after 7200 ticks");
		w.Reset();
		check(!w.Tick(true) && w.Readable() == 1 && w.Windows() == 1, "Reset starts both again");
	}
}

static void test_layer_processes(void)
{
	const uint32 A = 0x1000, B = 0x2000;
	uint32 hi = 0, lo = 0;
	{
		LayerProcesses p;
		check(!p.Wanted(0, 0) && !p.Wanted(0, 500), "no layer: never");
		check(!p.Wanted(A, 100), "a layer first seen: not yet");
		check(!p.Wanted(A, 219), "119 ticks on: not yet");
		check(p.Wanted(A, 220), "120 ticks on: asked for");
		check(p.Wanted(A, 221), "and again while it is not learned (the call failed)");
		check(!p.Find(A, hi, lo), "not found before it is learned");
		p.Learn(A, 7, 8);
		check(!p.Wanted(A, 222) && !p.Wanted(A, 100000), "learned: never again");
		check(p.Find(A, hi, lo) && hi == 7 && lo == 8, "found, with its serial number");
		check(!p.Find(B, hi, lo), "another layer is not");
		check(!p.Wanted(B, 300) && p.Wanted(B, 420), "another layer waits its own two seconds");
		p.Clear();
		check(!p.Find(A, hi, lo) && !p.Wanted(A, 1000) && p.Wanted(A, 1120), "Clear forgets both lists");
	}
	{
		// The lists hold 64 layers; one more starts them again
		LayerProcesses p;
		for (uint32 i = 1; i <= 64; i++)
			p.Wanted(i, 0);
		check(p.Wanted(1, 200), "64 layers seen: the first is still known as seen");
		check(!p.Wanted(65, 200), "a 65th is new");
		check(!p.Wanted(1, 200) && !p.Wanted(1, 319) && p.Wanted(1, 320), "and the first is taken for new after it");
		LayerProcesses q;
		for (uint32 i = 1; i <= 64; i++) {
			q.Wanted(i, 0);
			q.Learn(i, i, i);
		}
		check(q.Find(64, hi, lo), "64 processes learned");
		check(q.Wanted(1, 500), "at the next event the 64 are forgotten: the first is asked for again");
		check(!q.Find(64, hi, lo), "and none is found");
	}
}

static void test_sleep_limit(void)
{
	check(SleepLimit(0) == 1 && SleepLimit(14) == 1, "the pointer moved within 15 ticks: one tick");
	check(SleepLimit(15) == 3 && SleepLimit(100000) == 3, "at rest: three ticks");
	check(SleepLimit(-5) == 1, "a move noted after the count (never negative in use): one tick");
}

int main(void)
{
	test_install_wait();
	test_layer_processes();
	test_sleep_limit();
	printf("%d checks, %d failed\n", checks, fails);
	printf(fails ? "FAILED\n" : "ok\n");
	return fails ? 1 : 0;
}
