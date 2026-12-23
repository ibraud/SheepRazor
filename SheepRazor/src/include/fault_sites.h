/*
 *  fault_sites.h - which guest faults that are stepped over get a line in
 *                  the log: the first at each place, and not too many a
 *                  second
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

#ifndef FAULT_SITES_H
#define FAULT_SITES_H

#include <stdint.h>
#include <atomic>

/*
 *  A table of the places (guest pcs) a kind of fault was seen at. note()
 *  counts the fault and says whether to write a line for it: true the
 *  first time at a place, unless FAULT_SITES_RATE lines were already
 *  written within the last second; such a place stays unmarked, so that
 *  its line comes at a later fault there. When the table is full, places
 *  not in it get no line; overflowed() is then true, once, for one line
 *  that says so.
 *
 *  It allocates nothing and takes no lock, so it can be called from a
 *  signal handler. Two threads may call note() at once; the worst that
 *  happens is two lines for one place.
 */

#define FAULT_SITES_SLOTS 256		// a power of two
#define FAULT_SITES_PROBES 8
#define FAULT_SITES_RATE 8			// lines a second

class fault_sites {
	std::atomic<uint32_t> slot[FAULT_SITES_SLOTS];	// pc + 1; 0 is free
	std::atomic<uint64_t> n_faults, n_sites, n_lines;
	std::atomic<uint64_t> second_start;				// of the lines counted below, usec
	std::atomic<uint32_t> second_lines;
	std::atomic<uint32_t> full;						// 1: full, 2: and said so

	bool within_rate(uint64_t now_usec)
	{
		const uint64_t start = second_start.load(std::memory_order_relaxed);
		if (now_usec - start >= 1000000 || now_usec < start) {
			second_start.store(now_usec, std::memory_order_relaxed);
			second_lines.store(0, std::memory_order_relaxed);
		}
		if (second_lines.load(std::memory_order_relaxed) >= FAULT_SITES_RATE)
			return false;
		second_lines.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

public:
	// Zero-initialised as a static object; no constructor, so that it is
	// ready before any code runs

	bool note(uint32_t pc, uint64_t now_usec)
	{
		n_faults.fetch_add(1, std::memory_order_relaxed);
		const uint32_t key = pc + 1 ? pc + 1 : 1;
		uint32_t i = (pc >> 2) * 2654435761u >> 24;
		for (int probe = 0; probe < FAULT_SITES_PROBES; probe++, i++) {
			std::atomic<uint32_t> &s = slot[i & (FAULT_SITES_SLOTS - 1)];
			const uint32_t have = s.load(std::memory_order_relaxed);
			if (have == key)
				return false;
			if (have != 0)
				continue;
			if (!within_rate(now_usec))
				return false;
			uint32_t expected = 0;
			if (!s.compare_exchange_strong(expected, key, std::memory_order_relaxed))
				return expected != key;		// another thread's fault took the slot: rare, and a line too many does no harm
			n_sites.fetch_add(1, std::memory_order_relaxed);
			n_lines.fetch_add(1, std::memory_order_relaxed);
			return true;
		}
		uint32_t was = 0;
		full.compare_exchange_strong(was, 1, std::memory_order_relaxed);
		return false;
	}

	// True once, after a place found no room in the table
	bool overflowed()
	{
		uint32_t was = 1;
		return full.compare_exchange_strong(was, 2, std::memory_order_relaxed);
	}

	uint64_t faults() const { return n_faults.load(std::memory_order_relaxed); }
	uint64_t sites() const { return n_sites.load(std::memory_order_relaxed); }
	uint64_t lines() const { return n_lines.load(std::memory_order_relaxed); }
};

#endif
