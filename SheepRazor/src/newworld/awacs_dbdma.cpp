/*
 *  awacs_dbdma.cpp - the built-in sound hardware of the NewWorld machine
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
 *  How it fits. Mac OS 9.1 and later play sound through Apple's own output
 *  component (sdev 'awgc'), which is PowerPC code and never calls the 68k
 *  component audio.cpp patches in. It finds a "soundchip" node in the Name
 *  Registry, loads a plug-in for the chip (GCAwacsPlugin) and one for the
 *  bus above it (DAVAudioPlugin), and those drive the hardware:
 *
 *  - the chip's three registers at the first "AAPL,address" of the bus
 *    node: sound control (+0x00), codec control (+0x10) and codec status
 *    (+0x20), little-endian;
 *  - a DBDMA channel at the second address: it runs a list of 16-byte
 *    commands in guest memory that the plug-in wrote, and interrupts when
 *    a command asks for it;
 *  - three interrupts, named by "driver-ist": the chip's, the output
 *    channel's and the input channel's.
 *
 *  The registers live in the pseudo-kernel's mac-io area, which is plain
 *  memory: nothing is trapped. That works because the plug-ins read back
 *  only what this file keeps there (the channel status, the command
 *  pointer, the chip's status) and never wait for a bit that only real
 *  hardware would set at the moment of a write. A thread of our own, the
 *  engine, looks at the channel's control register every few milliseconds
 *  (a write there is a mask and a value, so "nothing written" is zero),
 *  runs the command list while the channel is active, and hands the
 *  samples to the host's audio output.
 *
 *  Interrupts: this machine has no interrupt controller and no interrupt
 *  tree. "driver-ist" names a set this file lays out itself, in the form
 *  DriverServicesLib keeps them (InstallInterruptFunctions stores the
 *  handler in it), and the level 1 interrupt calls the handler found
 *  there.
 *
 *  Time: the plug-in's list plays two buffers of 12 ms in turn, and after
 *  each comes a command that is a STOP until the plug-in's client has
 *  refilled the other one. So the engine moves samples at the chip's rate
 *  by the host's clock, and not as fast as the host's output would take
 *  them; after a command that interrupts it also waits for the handler to
 *  have run before more samples go.
 *
 *  The registry also says what is connected to the chip ("sound-objects"
 *  and its counts, in name_registry.cpp): Apple's port handler sets the
 *  volume and the mutes of the ports it finds there, and with none the
 *  system volume stays at 0 and nothing plays.
 *
 *  Not here: sound input (the input channel never becomes active), the
 *  chip's own interrupt, and writes to the chip's registers less than a
 *  millisecond apart (see chip_look).
 */

#include "sysdeps.h"

#include <stdarg.h>
#include <math.h>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "thunks.h"
#include "macos_util.h"
#include "pseudo_kernel.h"
#include "awacs_dbdma.h"

// Where the registers are, in the pseudo-kernel's mac-io area (0xf3000000,
// 512 KB of plain memory). The offsets are the ones a Heathrow has, though
// the guest takes them from "AAPL,address" and not from us knowing that.
static const uint32 AWACS_BASE = 0xf3014000;
static const uint32 DMA_OUT_BASE = 0xf3008800;
static const uint32 DMA_IN_BASE = 0xf3008900;
static const uint32 MACIO_BASE = 0xf3000000, MACIO_SIZE = 0x80000;

// Chip registers
enum { AW_SOUND_CTRL = 0x00, AW_CODEC_CTRL = 0x10, AW_CODEC_STATUS = 0x20 };
// Codec status: valid data, revision 2, made by Crystal. The plug-in takes
// revision 2 for an AWACS (3: a Screamer, whose registers it reads back).
static const uint32 AW_STATUS_RESET = 0x00402100;

// DBDMA channel registers
enum { DB_CONTROL = 0x00, DB_STATUS = 0x04, DB_CMDPTR = 0x0c, DB_INT_SELECT = 0x10, DB_BRANCH_SELECT = 0x14 };
enum { DB_RUN = 0x8000, DB_PAUSE = 0x4000, DB_FLUSH = 0x2000, DB_WAKE = 0x1000, DB_DEAD = 0x0800, DB_ACTIVE = 0x0400, DB_BT = 0x0100 };
// DBDMA commands
enum { DB_OUTPUT_MORE = 0, DB_OUTPUT_LAST = 1, DB_INPUT_MORE = 2, DB_INPUT_LAST = 3, DB_STORE_QUAD = 4, DB_LOAD_QUAD = 5, DB_NOP = 6, DB_STOP = 7 };

// The interrupt set, as DriverServicesLib lays one out: a 32-byte header
// (+4: the parent's member, +12: the number of members), then 32 bytes for
// each member, numbered from 1, the first 16 of which belong to the header's
// block: member n has its lock at set + 32n + 16, then +8 a child set,
// +16 the refCon, +20 the handler, +24 the enabler, +28 the disabler.
enum { IST_SIZE = 32 + 32 * AWACS_INTERRUPTS + 16, IST_PARENT = IST_SIZE, IST_NOOP = IST_PARENT + 16, IST_TOTAL = IST_NOOP + 16 };
enum { ISTM_REFCON = 16, ISTM_HANDLER = 20, ISTM_ENABLER = 24, ISTM_DISABLER = 28 };
enum { MEMBER_CHIP = 1, MEMBER_DMA_OUT = 2, MEMBER_DMA_IN = 3 };

static uint32 ist_base;							// 0: not laid out yet

// The host's output
static std::mutex host_lock;
static awacs_put_fn host_put;
static awacs_queued_ms_fn host_queued_ms;

// The engine
static std::thread *engine_thread;				// never destroyed: an exit() elsewhere must not find it joinable
static std::atomic<bool> engine_quit(false);
static std::atomic<bool> engine_on(false);		// the registers are there to look at
static std::mutex engine_lock;					// the channel's state, against a guest restart
static uint32 ch_status;						// ChannelStatus
static uint32 ch_pc;							// the command being run
static uint32 ch_done;							// bytes of it already played
static uint32 ch_ptr_shown;						// what we last put into the command pointer register
static bool ch_idle;							// stopped at a STOP command

// A DMA interrupt for the guest, and its handler's return
static std::mutex irq_lock;
static std::condition_variable irq_cond;
static std::atomic<bool> irq_waiting(false);	// raised and not yet handled

static std::atomic<int> chip_volume(256);

// What happened, for AWACS_LOG
static unsigned long n_starts, n_stops, n_commands, n_buffers, n_bytes, n_irqs, n_irqs_late, n_stop_cmds, n_bad;

static FILE *log_file;
static void aw_log(const char *fmt, ...)
{
	if (!log_file)
		return;
	va_list args;
	va_start(args, fmt);
	fprintf(log_file, "%10.3f ", GetTicks_usec() / 1e6);
	vfprintf(log_file, fmt, args);
	va_end(args);
	fflush(log_file);
}


/*
 *  Guest memory. The registers and the command list are little-endian.
 */

// The host address of 'len' bytes the channel may touch: guest RAM or the mac-io area
static uint8 *guest_ptr(uint32 addr, uint32 len)
{
	if (addr - RAMBase < RAMSize && len <= RAMSize - (addr - RAMBase))
		return Mac2HostAddr(addr);
	if (addr - MACIO_BASE < MACIO_SIZE && len <= MACIO_SIZE - (addr - MACIO_BASE))
		return Mac2HostAddr(addr);
	return NULL;
}

static inline uint32 le32(const uint8 *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32)p[3] << 24);
}

static inline void put_le32(uint8 *p, uint32 v)
{
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static inline uint32 reg_read(uint32 addr)
{
	return le32(Mac2HostAddr(addr));
}

static inline void reg_write(uint32 addr, uint32 v)
{
	put_le32(Mac2HostAddr(addr), v);
}


/*
 *  The host's side
 */

void AwacsDbdmaSetHost(awacs_put_fn put, awacs_queued_ms_fn queued_ms)
{
	std::lock_guard<std::mutex> lock(host_lock);
	host_put = put;
	host_queued_ms = queued_ms;
}

int AwacsDbdmaVolume(void)
{
	return chip_volume;
}

uint32 AwacsDbdmaAddress(int n)
{
	static const uint32 addr[AWACS_ADDRESSES] = {AWACS_BASE, DMA_OUT_BASE, DMA_IN_BASE};
	return addr[n];
}

uint32 AwacsDbdmaInterruptSet(void)
{
	return ist_base;
}

uint32 AwacsDbdmaInterruptMember(int n)
{
	return MEMBER_CHIP + n;
}

// The chip's sample rate: sound control bits 8 to 10 divide 44100 Hz
static int chip_rate(void)
{
	static const int rate[8] = {44100, 29400, 22050, 17640, 14700, 11025, 8820, 7350};
	return rate[(reg_read(AWACS_BASE + AW_SOUND_CTRL) >> 8) & 7];
}

// Codec control holds the last register written to the chip: bits 12 to 14
// its number, the low 12 bits its value. Register 1 has the mutes (0x80 the
// speaker, 0x200 the headphones); registers 2 (headphones) and 4 (speaker)
// are attenuations of 1.5 dB a step, left in bits 6 to 9 and right in bits
// 0 to 3. The system volume goes into both, so the one seen last counts.
// We see only the writes that are still there when the engine looks, a
// millisecond apart; the port handler's ramps are 10 ms a step.
static uint32 codec_seen;
static int codec_mutes, codec_attenuation;

static void chip_look(void)
{
	const uint32 v = reg_read(AWACS_BASE + AW_CODEC_CTRL);
	if (v == codec_seen)
		return;
	codec_seen = v;
	const int reg = (v >> 12) & 7, data = v & 0xfff;
	if (reg == 1)
		codec_mutes = data & 0x280;
	else if (reg == 2 || reg == 4)
		codec_attenuation = ((data >> 6 & 15) + (data & 15)) / 2;
	const int vol = codec_mutes == 0x280 ? 0 : (int)(256.0 * pow(10.0, -1.5 * codec_attenuation / 20.0) + 0.5);
	aw_log("codec control %08x: register %d = %03x; volume %d/256\n", v, reg, data, vol);
	chip_volume = vol;
}


/*
 *  The DBDMA output channel
 */

static void ch_show_status(void)
{
	reg_write(DMA_OUT_BASE + DB_STATUS, ch_status);
}

static void ch_reset(void)
{
	ch_status = 0;
	ch_pc = ch_done = ch_ptr_shown = 0;
	ch_idle = false;
}

// A write to ChannelControl: the high half says which bits, the low half their values
static void ch_control(uint32 v)
{
	const uint32 mask = v >> 16, value = v & 0xffff;
	const uint32 writable = DB_RUN | DB_PAUSE | DB_FLUSH | DB_WAKE | 0xff;
	const uint32 old = ch_status;
	ch_status = (ch_status & ~(mask & writable)) | (value & mask & writable);
	if (mask & DB_DEAD & ~value)
		ch_status &= ~DB_DEAD;
	ch_status &= ~DB_FLUSH;					// done at once: nothing is held back
	if ((mask & DB_RUN) && (value & DB_RUN)) {
		// Run: from the command pointer the guest wrote. Also when the
		// channel was running: then we missed the stop that came before.
		ch_pc = reg_read(DMA_OUT_BASE + DB_CMDPTR);
		ch_ptr_shown = ch_pc;
		ch_done = 0;
		ch_idle = false;
		ch_status &= ~(DB_DEAD | DB_BT | DB_WAKE);
		n_starts++;
		aw_log("run: control %08x, commands at %08x, %d Hz, sound control %08x\n", v, ch_pc, chip_rate(), reg_read(AWACS_BASE + AW_SOUND_CTRL));
	} else if ((mask & DB_RUN) && (old & DB_RUN)) {
		ch_status &= ~(DB_DEAD | DB_BT | DB_WAKE | DB_ACTIVE);
		ch_idle = false;
		n_stops++;
		aw_log("stop: control %08x; so far %lu commands, %lu buffers, %lu bytes, %lu interrupts (%lu late), %lu STOPs\n", v,
			n_commands, n_buffers, n_bytes, n_irqs, n_irqs_late, n_stop_cmds);
	}
	if (ch_status & DB_WAKE) {
		ch_idle = false;					// look at the command again
		ch_status &= ~DB_WAKE;
	}
	if ((ch_status & DB_RUN) && !(ch_status & (DB_PAUSE | DB_DEAD)) && !ch_idle)
		ch_status |= DB_ACTIVE;
	else
		ch_status &= ~DB_ACTIVE;
	ch_show_status();
}

// Take a write out of ChannelControl, if there is one. The guest may write
// again at any moment: only a value we have seen is cleared.
static bool ch_written(uint32 base, uint32 &v)
{
	uint32 *reg = (uint32 *)Mac2HostAddr(base + DB_CONTROL);
	uint32 raw = __atomic_load_n(reg, __ATOMIC_SEQ_CST);
	if (raw == 0)
		return false;
	if (!__atomic_compare_exchange_n(reg, &raw, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
		return false;						// written again meanwhile: next time
	v = le32((const uint8 *)&raw);
	return true;
}

static void ch_poll(void)
{
	uint32 v;
	if (ch_written(DMA_OUT_BASE, v))
		ch_control(v);

	// The input channel takes RUN and never becomes active: nothing comes in
	if (ch_written(DMA_IN_BASE, v) && ((v >> 16) & DB_RUN)) {
		reg_write(DMA_IN_BASE + DB_STATUS, v & DB_RUN);
		aw_log("input channel: control %08x\n", v);
	}
}

static void ch_dead(const char *what, uint32 a)
{
	n_bad++;
	ch_status = (ch_status | DB_DEAD) & ~DB_ACTIVE;
	ch_show_status();
	aw_log("dead: %s %08x, command at %08x\n", what, a, ch_pc);
}

// i and b of a command: never, when the status bits match the select
// register, when they do not, always
static bool ch_condition(int how, uint32 select_reg)
{
	if (how == 0)
		return false;
	if (how == 3)
		return true;
	const uint32 sel = reg_read(select_reg);
	const bool match = ((ch_status ^ sel) & (sel >> 16) & 0xff) == 0;
	return how == 1 ? match : !match;
}

// Run commands until 'max' bytes of samples are out or the channel stops.
// After a command that interrupts, the ones that move no samples still
// run, as they would have by the time a handler looks: the plug-in's
// handler restarts a channel it finds stopped at the STOP that follows.
// Returns the bytes written to 'out'.
static int ch_run(uint8 *out, int max, bool &irq)
{
	int produced = 0;
	irq = false;
	for (int budget = 4096; budget > 0 && (ch_status & DB_ACTIVE) && produced < max; budget--) {
		uint8 *cmd = (ch_pc - RAMBase < RAMSize) ? guest_ptr(ch_pc, 16) : NULL;
		if (cmd == NULL) {
			ch_dead("no command at", ch_pc);
			break;
		}
		const uint32 w = le32(cmd), addr = le32(cmd + 4), dep = le32(cmd + 8);
		const uint32 count = w & 0xffff;
		const int op = w >> 28, how_irq = (w >> 20) & 3, how_branch = (w >> 18) & 3;
		if (irq && op <= DB_INPUT_LAST)
			break;							// the handler first
		bool branches = true;
		switch (op) {
			case DB_OUTPUT_MORE:
			case DB_OUTPUT_LAST: {
				const uint8 *src = guest_ptr(addr, count);
				if (src == NULL) {
					ch_dead("no samples at", addr);
					return produced;
				}
				int n = count - ch_done;
				if (n > max - produced)
					n = max - produced;
				memcpy(out + produced, src + ch_done, n);
				produced += n;
				ch_done += n;
				n_bytes += n;
				if (ch_done < count)
					return produced;		// the rest next time
				n_buffers++;
				put_le32(cmd + 12, ch_status << 16);	// xferStatus, and nothing left
				break;
			}
			case DB_INPUT_MORE:
			case DB_INPUT_LAST:
				put_le32(cmd + 12, (ch_status << 16) | count);	// nothing came in
				break;
			case DB_STORE_QUAD:
			case DB_LOAD_QUAD: {
				// The low 3 bits of the count: 4, 2 or 1 bytes between the
				// command's data word and the address
				const uint32 len = (count & 4) ? 4 : (count & 2) ? 2 : 1;
				uint8 *p = guest_ptr(addr, len);
				if (p == NULL) {
					ch_dead("no quad at", addr);
					return produced;
				}
				if (op == DB_STORE_QUAD)
					memcpy(p, cmd + 8, len);
				else
					memcpy(cmd + 8, p, len);
				put_le32(cmd + 12, ch_status << 16);
				branches = false;			// their third word is data
				break;
			}
			case DB_NOP:
				break;
			case DB_STOP:
				ch_idle = true;
				ch_status &= ~DB_ACTIVE;
				ch_show_status();
				n_stop_cmds++;
				aw_log("STOP command at %08x\n", ch_pc);
				return produced;
		}
		n_commands++;
		ch_done = 0;
		if (ch_condition(how_irq, DMA_OUT_BASE + DB_INT_SELECT))
			irq = true;
		if (branches && ch_condition(how_branch, DMA_OUT_BASE + DB_BRANCH_SELECT)) {
			ch_pc = dep;
			if (!(ch_status & DB_BT)) {
				ch_status |= DB_BT;
				ch_show_status();
			}
		} else
			ch_pc += 16;

		// The command pointer register follows, unless the guest has
		// written there since (it does so only with the channel stopped)
		uint32 *reg = (uint32 *)Mac2HostAddr(DMA_OUT_BASE + DB_CMDPTR);
		uint32 was, now;
		put_le32((uint8 *)&was, ch_ptr_shown);
		put_le32((uint8 *)&now, ch_pc);
		if (__atomic_compare_exchange_n(reg, &was, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
			ch_ptr_shown = ch_pc;
	}
	return produced;
}


/*
 *  The engine: one thread, from the first AwacsDbdmaStart() to the exit
 */

// The channel moves samples at the chip's rate by the host's clock, as the
// hardware does, and not as fast as the host would take them: the plug-in
// counts on the time one of its buffers takes to play (12 ms) to have the
// next one ready, and ends its list with a STOP command until it is. The
// host is given this much silence first, beyond what it takes in one go,
// and the rate is bent by a twentieth to keep about that much there.
const int HOST_CUSHION_MS = 15;

static void engine_func(void)
{
	static uint8 buf[4096];
	uint64 due = 0;								// when the next sample is due; 0 with the channel stopped
	while (!engine_quit) {
		bool irq = false;
		int produced = 0;
		if (engine_on) {
			std::lock_guard<std::mutex> lock(engine_lock);
			ch_poll();
			chip_look();
			if (ch_status & DB_ACTIVE) {
				awacs_put_fn put;
				awacs_queued_ms_fn queued_ms;
				{
					std::lock_guard<std::mutex> hlock(host_lock);
					put = host_put;
					queued_ms = host_queued_ms;
				}
				const int rate = chip_rate();
				const uint64 now = GetTicks_usec();
				const int queued = (put && queued_ms) ? queued_ms() : HOST_CUSHION_MS;
				if (due == 0 || now > due + 100000) {
					// Starting, or too far behind to catch up
					due = now;
					if (put && queued < HOST_CUSHION_MS) {
						memset(buf, 0, sizeof(buf));
						for (int left = (HOST_CUSHION_MS - queued) * rate / 1000 * 4; left > 0; left -= sizeof(buf))
							put(buf, left < (int)sizeof(buf) ? left : (int)sizeof(buf), rate);
					}
				}
				if (now >= due) {
					// What is due, and a millisecond more: we sleep that long
					int max = (int)((now - due) * rate / 1000000 + rate / 1000) * 4;
					if (max > (int)sizeof(buf))
						max = sizeof(buf);
					produced = ch_run(buf, max, irq);
					if (produced && put)
						put(buf, produced, rate);
					const int speed = queued < HOST_CUSHION_MS / 2 ? 105 : queued > HOST_CUSHION_MS * 2 ? 95 : 100;
					due += (uint64)(produced / 4) * 100000000 / ((uint64)rate * speed);
				}
			} else
				due = 0;
		}
		if (irq) {
			// The handler runs on the emulation thread, from the level 1
			// interrupt. Wait for it before more samples go out: for a
			// quarter of a second at most, and not once the guest writes
			// to the channel, which it may do with interrupts held off.
			std::unique_lock<std::mutex> lock(irq_lock);
			irq_waiting = true;
			n_irqs++;
			SetInterruptFlag(INTFLAG_AUDIO);
			TriggerInterrupt();
			bool handled = false;
			for (int ms = 0; ms < 250 && !handled && !engine_quit; ms++) {
				handled = irq_cond.wait_for(lock, std::chrono::milliseconds(1), [] { return !irq_waiting.load(); });
				if (!handled && reg_read(DMA_OUT_BASE + DB_CONTROL) != 0)
					break;
			}
			if (!handled) {
				n_irqs_late++;
				aw_log("interrupt %lu not handled yet\n", n_irqs);
			}
			continue;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

bool AwacsDbdmaIrqPending(void)
{
	return irq_waiting;
}

void AwacsDbdmaInterrupt(void)
{
	if (ist_base == 0)
		return;
	const uint32 member = ist_base + 32 * MEMBER_DMA_OUT + 16;
	const uint32 handler = ReadMacInt32(member + ISTM_HANDLER), ref_con = ReadMacInt32(member + ISTM_REFCON);

	// Not once the guest has stopped the channel (RUN clear, or about to
	// be): the plug-in masks its interrupt first, and our enabler and
	// disabler do nothing, so this is where a late one is dropped
	const uint32 control = reg_read(DMA_OUT_BASE + DB_CONTROL);
	const bool stopped = !(reg_read(DMA_OUT_BASE + DB_STATUS) & DB_RUN) || ((control >> 16) & ~control & DB_RUN);
	if (handler != ist_base + IST_NOOP && !stopped)
		call_macos4(handler, ist_base, MEMBER_DMA_OUT, ref_con, 1);
	{
		std::lock_guard<std::mutex> lock(irq_lock);
		irq_waiting = false;
	}
	irq_cond.notify_all();
}


/*
 *  Start, and start again when the guest restarts
 */

bool AwacsDbdmaStart(void)
{
	if (!PkActive() || PrefsFindBool("nosound"))
		return false;
	{
		std::lock_guard<std::mutex> lock(host_lock);
		if (host_put == NULL)
			return false;
	}
	if (log_file == NULL) {
		const char *path = getenv("AWACS_LOG");
		if (path && *path)
			log_file = fopen(path, "w");
	}

	std::lock_guard<std::mutex> lock(engine_lock);
	ch_reset();
	memset(Mac2HostAddr(AWACS_BASE), 0, 0x100);
	memset(Mac2HostAddr(DMA_OUT_BASE), 0, 0x200);	// both channels
	reg_write(AWACS_BASE + AW_CODEC_STATUS, AW_STATUS_RESET);
	chip_volume = 256;
	codec_seen = 0;
	codec_mutes = codec_attenuation = 0;

	// The interrupt set: three members with nothing installed. Each has an
	// enabler and a disabler to call, as the plug-in does around its own
	// handler; ours do nothing.
	if (ist_base == 0)
		ist_base = SheepMem::ReserveProc(IST_TOTAL);
	Mac_memset(ist_base, 0, IST_TOTAL);
	const uint32 noop = ist_base + IST_NOOP;
	WriteMacInt32(noop, noop + 8);					// its transition vector
	WriteMacInt32(noop + 8, 0x38600000);			// li r3,0
	WriteMacInt32(noop + 12, 0x4e800020);			// blr
	WriteMacInt32(ist_base + 4, ist_base + IST_PARENT);
	WriteMacInt32(ist_base + IST_PARENT + 4, ist_base + IST_PARENT);	// anything but the root set
	WriteMacInt32(ist_base + 12, AWACS_INTERRUPTS);
	for (int n = 1; n <= AWACS_INTERRUPTS; n++) {
		const uint32 member = ist_base + 32 * n + 16;
		WriteMacInt32(member + ISTM_HANDLER, noop);
		WriteMacInt32(member + ISTM_ENABLER, noop);
		WriteMacInt32(member + ISTM_DISABLER, noop);
	}
	{
		std::lock_guard<std::mutex> ilock(irq_lock);
		irq_waiting = false;
	}
	irq_cond.notify_all();

	aw_log("start: chip at %08x, DMA out at %08x, interrupt set at %08x\n", AWACS_BASE, DMA_OUT_BASE, ist_base);
	engine_on = true;
	if (engine_thread == NULL)
		engine_thread = new std::thread(engine_func);
	return true;
}

void AwacsDbdmaExit(void)
{
	engine_quit = true;
	irq_cond.notify_all();
	if (engine_thread && engine_thread->joinable())
		engine_thread->join();
	engine_on = false;
	if (log_file) {
		aw_log("exit: %lu runs, %lu stops, %lu commands, %lu buffers, %lu bytes, %lu interrupts (%lu late), %lu STOPs, %lu faults\n",
			n_starts, n_stops, n_commands, n_buffers, n_bytes, n_irqs, n_irqs_late, n_stop_cmds, n_bad);
		fclose(log_file);
		log_file = NULL;
	}
}
