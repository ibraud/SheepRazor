// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// A machine for the pseudo-kernel's MP services (pk_mp.h) with no emulator:
// a few registers, a sparse guest memory, and a clock that moves only when
// the test moves it or the kernel sleeps. So every time a test sees is
// exact, and a sleep costs no time.
//
// K is what the tests drive: the kernel on this machine.

#ifndef FAKE_PK_HOST_H
#define FAKE_PK_HOST_H

#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <map>

#include "pk_mp.h"

class FakePkHost : public PkHost {
public:
	enum { TPS = 25000000, TICKS_PER_US = TPS / 1000000 };
	static const uint64_t NO_KICK = ~(uint64_t)0;

	uint32_t g[32], cr, lr, pc_;
	std::map<uint32_t, uint32_t> mem;
	uint64_t now_us;
	uint64_t kick_at_us;		// another thread's kick, at this time; NO_KICK for none
	bool kick_pending;			// a kick that came while the kernel ran
	bool host_irq;				// a host interrupt flag nobody has taken
	bool alt;					// an alternate context runs: the emulator's CR cannot be posted to
	unsigned sleeps;
	bool stuck;					// a sleep for ever with no kick to come: the kernel would hang
	uint64_t alarm_due;			// the scheduler's last request for an interrupt (time base), 0 for none
	unsigned alarms;			// how many requests it made
	bool blue_safe;				// blue may lose the CPU where it is
	uint32_t ram_base_;			// where the guest's RAM starts, and its size
	uint32_t ram_size_;

	FakePkHost() { power_on(); }

	void power_on(void)
	{
		memset(g, 0, sizeof(g));
		cr = lr = pc_ = 0;
		mem.clear();
		now_us = 1000000;
		kick_at_us = NO_KICK;
		kick_pending = host_irq = alt = stuck = false;
		sleeps = 0;
		alarm_due = 0;
		alarms = 0;
		blue_safe = true;
		ram_base_ = 0;
		ram_size_ = 0x10000000;
	}

	uint32_t *gpr(void) { return g; }
	uint32_t pc(void) { return pc_; }

	void save_regs(PkRegs &to, uint32_t resume_pc)
	{
		memset(&to, 0, sizeof(to));
		memcpy(to.gpr, g, sizeof(g));
		to.cr = cr;
		to.lr = lr;
		to.pc = resume_pc;
	}

	void load_regs(const PkRegs &from)
	{
		memcpy(g, from.gpr, sizeof(g));
		cr = from.cr;
		lr = from.lr;
		pc_ = from.pc;
	}

	bool post_cr(uint32_t bits)
	{
		if (alt)
			return false;
		cr |= bits;
		return true;
	}

	uint32_t read32(uint32_t addr) { return mem.count(addr) ? mem[addr] : 0; }
	void write32(uint32_t addr, uint32_t value) { mem[addr] = value; }
	uint32_t ram_base(void) { return ram_base_; }
	uint32_t ram_size(void) { return ram_size_; }

	uint64_t timebase(void) { return now_us * TICKS_PER_US; }
	uint64_t timebase_hz(void) { return TPS; }
	uint64_t usec(void) { return now_us; }

	bool sleep(bool forever, uint64_t usec)
	{
		sleeps++;
		if (kick_pending) {
			kick_pending = false;
			return true;
		}
		if (kick_at_us != NO_KICK && (forever || kick_at_us <= now_us + usec)) {
			if (kick_at_us > now_us)
				now_us = kick_at_us;
			kick_at_us = NO_KICK;
			return true;
		}
		if (forever) {
			stuck = true;		// and let the kernel go on, as a kick would
			return true;
		}
		now_us += usec;
		return false;
	}

	bool host_interrupt(void) { return host_irq; }
	// The last line logged, for the tests that look for one
	char last_log[200];
	void log(const char *fmt, ...)
	{
		va_list args;
		va_start(args, fmt);
		vsnprintf(last_log, sizeof(last_log), fmt, args);
		va_end(args);
	}

	void alarm(uint64_t due) { alarm_due = due; alarms++; }
	bool blue_preemptible(void) { return blue_safe; }
};

namespace K {

static FakePkHost host;
static PkMp mp(host);

static uint32_t *const G = host.g;

static inline void reset(void)
{
	host.power_on();
	mp.reset();
}

// An MP call by whoever runs, with r3 to r9
static inline PkCall call(uint32_t sel, uint32_t a3 = 0, uint32_t a4 = 0, uint32_t a5 = 0, uint32_t a6 = 0,
	uint32_t a7 = 0, uint32_t a8 = 0, uint32_t a9 = 0)
{
	G[3] = a3; G[4] = a4; G[5] = a5; G[6] = a6; G[7] = a7; G[8] = a8; G[9] = a9;
	host.pc_ = 0x1000;
	return mp.call(sel);
}

static inline uint32_t pc(void) { return host.pc_; }
static inline uint32_t cur(void) { return mp.current(); }

// Time
static inline uint64_t now_us(void) { return host.now_us; }
static inline uint64_t tb(void) { return host.timebase(); }
static inline void advance_us(uint64_t us) { host.now_us += us; }
static inline void kick_at(uint64_t us) { host.kick_at_us = us; }
static inline void kick_now(void) { host.kick_pending = true; }
static inline void set_host_irq(bool on) { host.host_irq = on; }
static inline unsigned sleeps(void) { return host.sleeps; }
static inline bool stuck(void) { return host.stuck; }

// The emulator's side: guest memory, its CR, the interrupts posted for it
static inline uint32_t mem(uint32_t addr) { return host.read32(addr); }
static inline void set_mem(uint32_t addr, uint32_t v) { host.write32(addr, v); }
static inline uint32_t cr(void) { return host.cr; }
static inline void set_cr(uint32_t v) { host.cr = v; }
static inline void set_alt(bool on) { host.alt = on; }
static inline uint32_t posted(void) { return mp.posted_interrupts(); }
static inline void deliver(void) { mp.deliver_interrupts(); }
// A host interrupt was taken: blue's next refused wait is answered at once
static inline void pass(void) { mp.host_interrupt_taken(); }

// Sharing the CPU: an interrupt reaches the scheduler (irq: with something
// for the 68k), the interrupt it asked for, and whether blue may lose the CPU
static inline bool interrupt(bool irq = false) { return mp.timeslice(irq); }
static inline uint64_t alarm(void) { return host.alarm_due; }
static inline unsigned alarms(void) { return host.alarms; }
static inline void set_blue_safe(bool on) { host.blue_safe = on; }

// The kernel's state
static inline int state(uint32_t task) { const PkTask *t = mp.task(task); return t ? (int)t->state : -1; }
static inline size_t waiters(void) { return mp.wait_table().size(); }
static inline uint32_t first(uint32_t obj) { return mp.wait_table().first(obj); }
static inline unsigned check(void) { PkMp::TaskCounts n; return mp.check(n, stdout); }

}

#endif
