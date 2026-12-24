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
#include "dbdma_channel.h"
#include "thread_name.h"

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
static std::mutex engine_lock;					// the channel's and the codec's state, against a guest restart
static DbdmaChannel channel;					// the output channel
static AwacsCodec codec;

// A DMA interrupt for the guest, and its handler's return
static std::mutex irq_lock;
static std::condition_variable irq_cond;
static std::atomic<bool> irq_waiting(false);	// raised and not yet handled

static std::atomic<int> chip_volume(256);

// What happened, for AWACS_LOG, besides the channel's own counts
static unsigned long n_irqs, n_irqs_late;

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
 *  Guest memory. The registers are little-endian.
 */

// What the channel may touch: guest RAM, and for samples and quads the
// mac-io area too
class GuestMemory : public DbdmaMemory {
public:
	uint8_t *ram(uint32_t addr, uint32_t len)
	{
		if (addr - RAMBase < RAMSize && len <= RAMSize - (addr - RAMBase))
			return Mac2HostAddr(addr);
		return NULL;
	}

	uint8_t *data(uint32_t addr, uint32_t len)
	{
		if (addr - MACIO_BASE < MACIO_SIZE && len <= MACIO_SIZE - (addr - MACIO_BASE))
			return Mac2HostAddr(addr);
		return ram(addr, len);
	}
};

static GuestMemory guest_memory;

static inline uint32 reg_read(uint32 addr)
{
	const uint8 *p = Mac2HostAddr(addr);
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32)p[3] << 24);
}

static inline void reg_write(uint32 addr, uint32 v)
{
	uint8 *p = Mac2HostAddr(addr);
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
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

static int chip_rate(void)
{
	return awacs_sample_rate(reg_read(AWACS_BASE + AW_SOUND_CTRL));
}

// The codec's registers reach the chip through codec control, which holds
// the last one written (see AwacsCodec). We see only the writes that are
// still there when the engine looks, a millisecond apart; the port
// handler's ramps are 10 ms a step.
static void chip_look(void)
{
	const uint32 v = reg_read(AWACS_BASE + AW_CODEC_CTRL);
	if (!codec.write(v))
		return;
	const int vol = codec.volume();
	aw_log("codec control %08x: register %d = %03x; volume %d/256\n", v, AwacsCodec::reg_of(v), AwacsCodec::data_of(v), vol);
	chip_volume = vol;
}


/*
 *  The DBDMA channels: writes to their control registers
 */

static void ch_poll(void)
{
	uint32 v;
	if (DbdmaChannel::take_control(Mac2HostAddr(DMA_OUT_BASE), v)) {
		const DbdmaChannel::Counts &n = channel.counts;
		switch (channel.control(v)) {
		case DbdmaChannel::STARTED:
			aw_log("run: control %08x, commands at %08x, %d Hz, sound control %08x\n", v, channel.command_pointer(), chip_rate(), reg_read(AWACS_BASE + AW_SOUND_CTRL));
			break;
		case DbdmaChannel::STOPPED:
			aw_log("stop: control %08x; so far %lu commands, %lu buffers, %lu bytes, %lu interrupts (%lu late), %lu STOPs\n", v,
				n.commands, n.buffers, n.bytes, n_irqs, n_irqs_late, n.stop_cmds);
			break;
		case DbdmaChannel::NOTHING:
			break;
		}
	}

	// The input channel takes RUN and never becomes active: nothing comes in
	if (DbdmaChannel::take_control(Mac2HostAddr(DMA_IN_BASE), v) && ((v >> 16) & DB_RUN)) {
		reg_write(DMA_IN_BASE + DB_STATUS, v & DB_RUN);
		aw_log("input channel: control %08x\n", v);
	}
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
	name_this_thread("AWACS DMA");
	static uint8 buf[4096];
	uint64 due = 0;								// when the next sample is due; 0 with the channel stopped
	while (!engine_quit) {
		bool irq = false;
		int produced = 0;
		if (engine_on) {
			std::lock_guard<std::mutex> lock(engine_lock);
			ch_poll();
			chip_look();
			if (channel.active()) {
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
					produced = channel.run(buf, max, irq);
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
	channel.attach(&guest_memory, Mac2HostAddr(DMA_OUT_BASE), aw_log);
	channel.reset();
	memset(Mac2HostAddr(AWACS_BASE), 0, 0x100);
	memset(Mac2HostAddr(DMA_OUT_BASE), 0, 0x200);	// both channels
	reg_write(AWACS_BASE + AW_CODEC_STATUS, AW_STATUS_RESET);
	codec.reset();
	chip_volume = 256;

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
		const DbdmaChannel::Counts &n = channel.counts;
		aw_log("exit: %lu runs, %lu stops, %lu commands, %lu buffers, %lu bytes, %lu interrupts (%lu late), %lu STOPs, %lu faults\n",
			n.starts, n.stops, n.commands, n.buffers, n.bytes, n_irqs, n_irqs_late, n.stop_cmds, n.faults);
		fclose(log_file);
		log_file = NULL;
	}
}
