/*
 *  vm_bulk.h - Which parts of the one block of guest memory are given out
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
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

#ifndef VM_BULK_H
#define VM_BULK_H

#include <stddef.h>

// With MEM_BULK (64-bit Windows) guest memory is one block, and vm_alloc.cpp
// gives out parts of it. This is its record of them, in offsets from the
// block's start, with no call to the host: tests/vmalloc runs it alone.
//
// Parts are given out upwards, from "top". One given back is kept, and the
// same place can be had again with acquire_fixed (the frame buffer at a
// change of mode, which asks for its old address) or by an acquire that
// fits; the topmost one moves "top" back down instead, so that it can grow
// where it is.
struct vm_bulk_map {
	enum { MAX_PARTS = 64 };
	static const size_t FAILED = (size_t)-1;

	size_t limit;		// the block's size
	size_t unit;		// parts are a whole number of these
	size_t top;			// end of the topmost part given out
	size_t high;		// the highest "top" has been: memory below it was used
	struct part { size_t addr, size; bool free; } parts[MAX_PARTS];
	int count;

	void init(size_t block_size, size_t alloc_unit)
	{
		limit = block_size;
		unit = alloc_unit;
		top = high = 0;
		count = 0;
	}

	size_t round_up(size_t size) const { return (size + unit - 1) / unit * unit; }

	// Anywhere. Returns the offset, or FAILED when the block is full.
	// *again is set when the part was given out before: its memory is not
	// zero any more.
	size_t acquire(size_t size, bool *again)
	{
		const size_t need = round_up(size);
		*again = false;
		for (int i = 0; i < count; i++)
			if (parts[i].free && parts[i].size >= need) {
				parts[i].free = false;
				*again = true;
				return parts[i].addr;
			}
		if (need < size || need > limit || top > limit - need)
			return FAILED;
		const size_t addr = top;
		*again = addr < high;
		top += need;
		note(addr, need);
		return addr;
	}

	// At addr. Returns 0 for a new part, 1 for one given back before (its
	// memory is not zero any more), -1 when the place is not to be had:
	// past the block's end, or in or across a part that is in use.
	int acquire_fixed(size_t addr, size_t size)
	{
		const size_t need = round_up(size);
		if (need < size || need > limit || addr > limit - need)
			return -1;
		if (addr >= top) {
			const int again = addr < high;
			top = addr + need;
			note(addr, need);
			return again;
		}
		for (int i = 0; i < count; i++)
			if (parts[i].free && parts[i].addr == addr && parts[i].size >= need) {
				parts[i].free = false;
				return 1;
			}
		return -1;
	}

	// Gives the part at addr back. False when no part in use starts there.
	bool release(size_t addr)
	{
		for (int i = 0; i < count; i++)
			if (!parts[i].free && parts[i].addr == addr) {
				if (addr + parts[i].size == top) {
					top = addr;
					parts[i] = parts[--count];
				} else
					parts[i].free = true;
				return true;
			}
		return false;
	}

private:
	// A part that finds no room in the table is never had again
	void note(size_t addr, size_t size)
	{
		if (top > high)
			high = top;
		if (count < MAX_PARTS) {
			parts[count].addr = addr;
			parts[count].size = size;
			parts[count].free = false;
			count++;
		}
	}
};

#endif
