/*
 *  frame_stats.cpp - What putting guest frames on the host costs (SS_FRAME_STATS)
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"
#ifdef USE_SDL3		// Built by every host; used by the SDL 3 video code only

#include "frame_stats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#ifdef __APPLE__
#include <mach/mach.h>		// task_info(), for the page fault count
#endif

namespace frame_stats {

static const char *const names[N] = {
	"vbl", "present", "lockwait", "convert", "upload", "clear", "render", "renderpresent", "fblock", "vblservice",
	"refresh", "events", "compare",
	"glread", "framewrite",
	"uplock", "upcopy", "upunlock",
	"pump", "ranks",
	"hostframe", "hostwin"
};
std::atomic<int> on(-1);					// Read from several threads; -1 until SS_FRAME_STATS is read
std::atomic<uint64_t> count[N], ns[N];
static std::atomic<uint64_t> upload_bytes, upload_faults, compare_bytes, compares_changed;
static std::atomic<uint64_t> torn_compares, torn_uploads, uploads_same, writes_skipped;
static std::atomic<uint64_t> compares_deferred;		// Compares put off while a picture was being written
static std::atomic<uint64_t> compares_waited, wait_us;	// Compares that waited for a write to end, and their waits
static std::atomic<uint64_t> wait_us_max;			// The longest wait, ended or not
static std::atomic<bool> pending_torn;
static std::atomic<uint32_t> compared_writes;		// Writes finished before the last changed compare
static std::atomic<uint64_t> first_write_end;		// End of the first write since the last compare, 0 if none
static std::atomic<uint64_t> write_lat_n, write_lat_ns, write_lat_max;	// From a write's end to the end of the compare after it
std::atomic<uint64_t> compare_range;			// Bytes of the frame the compares looked at (each against the copy)
std::atomic<uint64_t> host_win_bytes;			// Seamless: bytes given to the host windows' textures


bool read_setting(void)
{
	const char *e = getenv("SS_FRAME_STATS");
	const int o = e && *e && strcmp(e, "0") != 0;
	on.store(o, std::memory_order_relaxed);
	return o > 0;
}

// Redraw thread, the only one to set it: the longest wait for a write
static void wait_max(uint64_t us)
{
	if (us > wait_us_max.load(std::memory_order_relaxed))
		wait_us_max.store(us, std::memory_order_relaxed);
}

// Redraw thread: a compare put off, a picture still being written after
// waiting us microseconds
void write_skip(uint64_t us)
{
	if (enabled()) {
		compares_deferred.fetch_add(1, std::memory_order_relaxed);
		wait_max(us);
	}
}

// Redraw thread: a compare that waited us microseconds for a write to end
void write_wait(uint64_t us)
{
	if (enabled()) {
		compares_waited.fetch_add(1, std::memory_order_relaxed);
		wait_us.fetch_add(us, std::memory_order_relaxed);
		wait_max(us);
	}
}

// Emulation thread: a write into the guest frame has ended
void written(void)
{
	if (!enabled())
		return;
	uint64_t none = 0;
	first_write_end.compare_exchange_strong(none, SDL_GetTicksNS());
}

// Redraw thread: one compare done, begun at t0; s0, s1 = frame_write_seq
// before and after
void compared(bool changed, uint64_t t0, uint32_t s0, uint32_t s1, uint64_t bytes)
{
	if (!enabled())
		return;
	uint64_t w = first_write_end;
	if (w && w <= t0 && first_write_end.compare_exchange_strong(w, 0)) {	// A write ended before this compare began
		const uint64_t lat = SDL_GetTicksNS() - w;
		write_lat_n.fetch_add(1, std::memory_order_relaxed);
		write_lat_ns.fetch_add(lat, std::memory_order_relaxed);
		uint64_t m = write_lat_max;
		while (lat > m && !write_lat_max.compare_exchange_weak(m, lat))
			;
	}
	if (!changed)
		return;
	compares_changed.fetch_add(1, std::memory_order_relaxed);
	compare_bytes.fetch_add(bytes, std::memory_order_relaxed);
	if ((s0 & 1) || s0 != s1) {		// A write went on during the compare
		torn_compares.fetch_add(1, std::memory_order_relaxed);
		pending_torn = true;
	}
	compared_writes = s1 >> 1;
}

// Page faults so far, in the whole process (0 when off or not counted here)
uint64_t faults(void)
{
#ifdef __APPLE__
	if (!enabled())
		return 0;
	task_events_info_data_t info;
	mach_msg_type_number_t n = TASK_EVENTS_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&info, &n) == KERN_SUCCESS)
		return (uint32_t)info.faults;
#endif
	return 0;
}

// Emulation thread: a texture upload of the given size; faults0 = faults()
// before it
void uploaded(uint64_t bytes, uint64_t faults0)
{
	if (!enabled())
		return;
	upload_bytes.fetch_add(bytes, std::memory_order_relaxed);
	if (faults0)
		upload_faults.fetch_add((uint32_t)(faults() - faults0), std::memory_order_relaxed);
	if (pending_torn.exchange(false))
		torn_uploads.fetch_add(1, std::memory_order_relaxed);
	static uint32_t last = 0;
	const uint32_t w = compared_writes;
	if (w == last)
		uploads_same.fetch_add(1, std::memory_order_relaxed);
	else if (w - last > 1)
		writes_skipped.fetch_add(w - last - 1, std::memory_order_relaxed);
	last = w;
}

// Redraw thread: print what was counted, every 5 seconds
void report(void)
{
	if (!enabled())
		return;
	static uint64_t last = 0;
	const uint64_t t = SDL_GetTicksNS();
	if (!last) {
		last = t;
		return;
	}
	if (t - last < 5000000000ULL)
		return;
	const double s = (t - last) / 1e9;
	last = t;
	std::string line;
	char buf[160];
	snprintf(buf, sizeof(buf), "frame-stats at %.0fs, over %.1fs:", t / 1e9, s);
	line += buf;
	const uint64_t uploads = count[UPLOAD].load(std::memory_order_relaxed);
	for (int k = 0; k < N; k++) {
		const uint64_t n = count[k].exchange(0), d = ns[k].exchange(0);
		if (!n)
			continue;
		snprintf(buf, sizeof(buf), " %s %.1f/s %.2fms/s(%.0fus)", names[k], n / s, d / 1e6 / s, d / 1e3 / n);
		line += buf;
	}
	snprintf(buf, sizeof(buf), " | upload %.1fMB/s compare-copied %.1fMB/s changed %.1f/s torn-compares %.1f/s torn-uploads %.1f/s uploads-no-new-write %.1f/s writes-never-uploaded %.1f/s",
		upload_bytes.exchange(0) / 1e6 / s, compare_bytes.exchange(0) / 1e6 / s, compares_changed.exchange(0) / s,
		torn_compares.exchange(0) / s, torn_uploads.exchange(0) / s, uploads_same.exchange(0) / s, writes_skipped.exchange(0) / s);
	line += buf;
	const uint64_t waited = compares_waited.exchange(0), waited_us = wait_us.exchange(0);
	snprintf(buf, sizeof(buf), " compares-waited %.1f/s (%.2fms) compares-deferred %.1f/s wait-max %.2fms",
		waited / s, waited ? waited_us / 1e3 / waited : 0.0, compares_deferred.exchange(0) / s, wait_us_max.exchange(0) / 1e3);
	line += buf;
	const uint64_t uf = upload_faults.exchange(0);
	if (uploads) {
		snprintf(buf, sizeof(buf), " | upload-faults %.1f/upload", (double)uf / uploads);
		line += buf;
	}
	snprintf(buf, sizeof(buf), " | compared %.0fMB/s host-windows %.1fMB/s",
		compare_range.exchange(0) / 1e6 / s, host_win_bytes.exchange(0) / 1e6 / s);
	const std::string compared_part = buf;
	const uint64_t ln = write_lat_n.exchange(0), lns = write_lat_ns.exchange(0), lmax = write_lat_max.exchange(0);
	if (ln) {
		snprintf(buf, sizeof(buf), " | write-to-compare %.1f/s mean %.1fms max %.1fms", ln / s, lns / 1e6 / ln, lmax / 1e6);
		line += buf;
	}
	line += compared_part;
	fprintf(stderr, "%s\n", line.c_str());
}
}

#endif	// USE_SDL3
