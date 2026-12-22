// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// A machine for the DBDMA output channel (dbdma_channel.h) with no
// emulator: 64 KB of guest RAM at 0, and a device area at 0xf3000000 that
// holds the channel's registers. C is what the tests drive.

#ifndef FAKE_DBDMA_H
#define FAKE_DBDMA_H

#include <stdint.h>
#include <string.h>

#include "dbdma_channel.h"

namespace C {

enum { RAM_SIZE = 0x10000, DEV_BASE = 0xf3000000, DEV_SIZE = 0x80000, REGS = DEV_BASE + 0x8800 };

static uint8_t ram[RAM_SIZE];
static uint32_t dev_words[DEV_SIZE / 4];			// words, so that the registers are aligned
static uint8_t *const dev = (uint8_t *)dev_words;
static uint8_t *const regs = dev + (REGS - DEV_BASE);

class Memory : public DbdmaMemory {
public:
	uint8_t *ram(uint32_t addr, uint32_t len)
	{
		return (addr < RAM_SIZE && len <= RAM_SIZE - addr) ? C::ram + addr : NULL;
	}
	uint8_t *data(uint32_t addr, uint32_t len)
	{
		if (addr - DEV_BASE < DEV_SIZE && len <= DEV_SIZE - (addr - DEV_BASE))
			return dev + (addr - DEV_BASE);
		return ram(addr, len);
	}
};

static Memory memory;
static DbdmaChannel channel;

struct Counts {
	unsigned long starts, stops, commands, buffers, bytes, stop_cmds, faults;
};

// The machine as it starts: memory and registers zero, the channel stopped
static inline void reset(void)
{
	memset(ram, 0, sizeof(ram));
	memset(dev_words, 0, sizeof(dev_words));
	channel = DbdmaChannel();
	channel.attach(&memory, regs, NULL);
}

// A write to ChannelControl as the channel takes it: 0 nothing more, 1 it started, 2 it stopped
static inline int control(uint32_t v)
{
	const DbdmaChannel::Event e = channel.control(v);
	return e == DbdmaChannel::STARTED ? 1 : e == DbdmaChannel::STOPPED ? 2 : 0;
}

static inline bool take_control(uint32_t &v) { return DbdmaChannel::take_control(regs, v); }
static inline int run(uint8_t *out, int max, bool &irq) { return channel.run(out, max, irq); }
static inline uint32_t status(void) { return channel.channel_status(); }
static inline uint32_t pc(void) { return channel.command_pointer(); }

static inline Counts counts(void)
{
	const DbdmaChannel::Counts &n = channel.counts;
	const Counts c = {n.starts, n.stops, n.commands, n.buffers, n.bytes, n.stop_cmds, n.faults};
	return c;
}

}

#endif
