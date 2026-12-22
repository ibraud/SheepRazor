/*
 *  dbdma_channel.h - a DBDMA output channel and the AWACS codec's registers, without the emulator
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

/*
 *  Two parts of the NewWorld machine's sound hardware that are only state
 *  and rules, kept free of the emulator's headers so that tests/newworld
 *  can run them on command lists of its own:
 *
 *  - DbdmaChannel: the output channel's registers and its command
 *    interpreter. It runs a list of 16-byte little-endian commands in
 *    guest memory and gives the samples they name to its caller;
 *  - AwacsCodec: what the chip's registers say (the sample rate, the
 *    volume).
 *
 *  newworld/awacs_dbdma.cpp drives both: its thread paces the channel by
 *  the host's clock, hands the samples to the host's audio output and
 *  raises the interrupts.
 */

#ifndef DBDMA_CHANNEL_H
#define DBDMA_CHANNEL_H

#include <stdint.h>
#include <math.h>

// DBDMA channel registers, from the channel's base
enum { DB_CONTROL = 0x00, DB_STATUS = 0x04, DB_CMDPTR = 0x0c, DB_INT_SELECT = 0x10, DB_BRANCH_SELECT = 0x14 };
// ChannelStatus bits
enum { DB_RUN = 0x8000, DB_PAUSE = 0x4000, DB_FLUSH = 0x2000, DB_WAKE = 0x1000, DB_DEAD = 0x0800, DB_ACTIVE = 0x0400, DB_BT = 0x0100 };
// DBDMA commands
enum { DB_OUTPUT_MORE = 0, DB_OUTPUT_LAST = 1, DB_INPUT_MORE = 2, DB_INPUT_LAST = 3, DB_STORE_QUAD = 4, DB_LOAD_QUAD = 5, DB_NOP = 6, DB_STOP = 7 };

// Guest memory as the channel reaches it: the host address of len bytes,
// NULL where not all of them are there
class DbdmaMemory {
public:
	virtual ~DbdmaMemory() {}
	// Guest RAM alone: where a command list may be
	virtual uint8_t *ram(uint32_t addr, uint32_t len) = 0;
	// RAM or device registers: where samples and quads may be
	virtual uint8_t *data(uint32_t addr, uint32_t len) = 0;
};

class DbdmaChannel {
public:
	typedef void (*LogFn)(const char *fmt, ...);

	// What a write to ChannelControl did
	enum Event { NOTHING, STARTED, STOPPED };

	struct Counts {
		unsigned long starts, stops, commands, buffers, bytes, stop_cmds, faults;
	};

	DbdmaChannel();

	// regs: the channel's registers in host memory (0x18 bytes at least,
	// at an address a 32-bit word may be read and written at), which the
	// guest reads and writes too
	void attach(DbdmaMemory *mem, uint8_t *regs, LogFn log);

	// As after a reset of the machine: stopped, at no command. Counts stay.
	void reset(void);

	// Take a write out of ChannelControl, if there is one. The guest may
	// write again at any moment: only a value seen here is cleared.
	static bool take_control(uint8_t *regs, uint32_t &v);

	// A write to ChannelControl: the high half says which bits, the low
	// half their values
	Event control(uint32_t v);

	// Run commands until max bytes of samples are in out or the channel
	// stops; returns the bytes. irq: a command asked for an interrupt.
	// After a command that interrupts, the ones that move no samples still
	// run, as they would have by the time a handler looks: the plug-in's
	// handler restarts a channel it finds stopped at the STOP that follows.
	int run(uint8_t *out, int max, bool &irq);

	bool active(void) const { return (status & DB_ACTIVE) != 0; }
	uint32_t channel_status(void) const { return status; }
	uint32_t command_pointer(void) const { return pc; }

	Counts counts;

private:
	struct Command {
		int op, how_irq, how_branch;
		uint32_t count, addr, dep;
	};

	void show_status(void);
	void show_command_pointer(void);
	void dead(const char *what, uint32_t a);
	bool condition(int how, uint32_t select_reg) const;
	bool output(const Command &c, uint8_t *cmd, uint8_t *out, int max, int &produced);
	bool quad(const Command &c, uint8_t *cmd);
	void stop_command(void);
	void next_command(const Command &c, bool branches, bool &irq);

	DbdmaMemory *mem;
	uint8_t *regs;
	LogFn log;
	uint32_t status;			// ChannelStatus
	uint32_t pc;				// the command being run
	uint32_t done;				// bytes of it already played
	uint32_t ptr_shown;			// what we last put into the command pointer register
	bool idle;					// stopped at a STOP command
};

/*
 *  The AWACS chip's registers
 */

// Sound control: bits 8 to 10 divide 44100 Hz
static inline int awacs_sample_rate(uint32_t sound_ctrl)
{
	static const int rate[8] = {44100, 29400, 22050, 17640, 14700, 11025, 8820, 7350};
	return rate[(sound_ctrl >> 8) & 7];
}

// Codec control holds the last register written to the chip: bits 12 to 14
// its number, the low 12 bits its value. Register 1 has the mutes (0x80 the
// speaker, 0x200 the headphones); registers 2 (headphones) and 4 (speaker)
// are attenuations of 1.5 dB a step, left in bits 6 to 9 and right in bits
// 0 to 3. The system volume goes into both, so the one seen last counts.
class AwacsCodec {
public:
	AwacsCodec() { reset(); }

	void reset(void)
	{
		seen = 0;
		mutes = attenuation = 0;
	}

	static int reg_of(uint32_t codec_ctrl) { return (codec_ctrl >> 12) & 7; }
	static int data_of(uint32_t codec_ctrl) { return codec_ctrl & 0xfff; }

	// The codec control register as it reads now. False if that is the
	// write seen last.
	bool write(uint32_t codec_ctrl)
	{
		if (codec_ctrl == seen)
			return false;
		seen = codec_ctrl;
		const int reg = reg_of(codec_ctrl), data = data_of(codec_ctrl);
		if (reg == 1)
			mutes = data & 0x280;
		else if (reg == 2 || reg == 4)
			attenuation = ((data >> 6 & 15) + (data & 15)) / 2;
		return true;
	}

	// 0 to 256
	int volume(void) const
	{
		return mutes == 0x280 ? 0 : (int)(256.0 * pow(10.0, -1.5 * attenuation / 20.0) + 0.5);
	}

private:
	uint32_t seen;
	int mutes, attenuation;
};

#endif
