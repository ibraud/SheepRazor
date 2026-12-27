/*
 *  pk_mp.h - the MP services of the NewWorld pseudo-kernel: tasks, queues,
 *            semaphores, event groups, critical regions and timers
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
 *  PkMp is the kernel's object model and its scheduler. It knows nothing of
 *  the emulator: the CPU's registers, guest memory, the clock and the
 *  emulation thread's sleep reach it through PkHost, which pseudo_kernel.cpp
 *  implements for the emulator and tests/newworld for a machine of its own.
 *
 *  One CPU. The blue task is the emulator with its native code; MP tasks
 *  are coroutines on the CPU thread. Blue is never given an object while
 *  it waits: a wait it cannot meet at once returns kMPTimeoutErr (duration
 *  0) or kMPBlueBlockingErr, and blue asks again. Arguments and results
 *  are in r3-r10 as the NanoKernel's handlers use them.
 *
 *  Sharing the CPU. The rules are Apple's ("Multiprocessing Services":
 *  Task Scheduling, MPSetTaskWeight, MPYield) and those the NanoKernel's
 *  author gave in public (comp.sys.mac.programmer.help, 2001-10-25):
 *  - blue ("the Mac OS task") is one of the tasks that share the CPU;
 *  - a task runs until it ends, blocks or is preempted; when its time is
 *    up it goes to the end of the queue of ready tasks;
 *  - its time is its weight's share (1 to 10000, 100 unless
 *    MPSetTaskWeight says otherwise, blue's too) of the ready tasks' weights;
 *  - 68k interrupts come before everything: blue takes the CPU for one at
 *    once, and gives it back to the task it took it from;
 *  - a task that was blocked and can go on runs before the ready ones that
 *    were not, for one slice at most; blue the same when its wait ends.
 *  Neither source gives the length of a slice: here weight 100 gets
 *  PK_SLICE_MS (set_slice()). All of it happens in timeslice(), which the
 *  host calls at every interrupt, and where a task or blue gives the CPU
 *  up. The host's alarm (PkHost::alarm) brings an interrupt when a slice
 *  ends while more than one can run; with one it is never set, and a
 *  system without ready MP tasks runs as it did before there were slices.
 *  Blue loses the CPU only where the host says it may (blue_preemptible).
 *  set_preempt(false) is the kernel as it was: a task runs until it waits,
 *  delays, yields or ends, and blue until it sleeps.
 *
 *  Waiting and waking. Everything here runs on the emulation thread alone:
 *  the MP calls, the tasks, the timers and every post to an object. So "is
 *  there something to do?" and "sleep" cannot be split by a post. The one
 *  thing that comes from other threads is a host interrupt, which ends
 *  PkHost::sleep (pk_wait.h's PkSleeper keeps a kick that comes before the
 *  sleep).
 *
 *  schedule() is the idle loop. With no task ready it sleeps until the
 *  first of: a kick; the end of blue's delay or wait; the next armed
 *  timer; the end of the next task's wait or delay. It polls nothing.
 *
 *  MP tasks that wait are in the wait table, per object, the longest
 *  waiting first; a post wakes that one. Blue watches: the first time
 *  since it last slept that an object has nothing for it, it is answered
 *  at once, as the NanoKernel answers; asked again with nothing changed in
 *  between, it sleeps until one of the objects it asked for has something
 *  (or is deleted), an interrupt comes, or the caller's time is up. Then
 *  it gets the same answer as before and asks again. The answer at once
 *  the first time matters: the system's idle loop asks for two objects in
 *  turn, and sleeping at each one held everything an interrupt brought
 *  until the next interrupt.
 */

#ifndef PK_MP_H
#define PK_MP_H

#include <stdint.h>
#include <stdio.h>
#include <map>
#include <deque>

#include "pk_wait.h"

enum {
	kMPNoCpuPluginErr = -29286,
	kMPBlueBlockingErr = -29293,
	kMPDeletedErr = -29295,
	kMPTimeoutErr = -29296,
	kMPInsufficientResourcesErr = -29298,
	kMPInvalidIDErr = -29299,
	kParamErrMP = -50
};

// MPOpaqueIDClass values; MPGetNextID takes them from the guest
enum { ID_PROCESS = 1, ID_TASK = 2, ID_TIMER = 3, ID_QUEUE = 4, ID_SEMAPHORE = 5,
	ID_CRITICAL = 6, ID_ADDRSPACE = 8, ID_EVENT = 9, ID_AREA = 11, ID_NOTIFY = 12 };

// Objects that exist before the system starts
const uint32_t PK_PROCESS = 0x00000001;
const uint32_t PK_BLUE = 0x00050001;
const uint32_t PK_PAGE_QUEUE = 0x00040001;
const uint32_t PK_RAM_AREA = 0x000a0001;
const uint32_t PK_CPU = 0x00020001;

const uint32_t PK_WEIGHT_DEFAULT = 100, PK_WEIGHT_MAX = 10000;	// MPSetTaskWeight
const unsigned PK_SLICE_MS = 10;				// the slice of weight 100; our choice, see above
const unsigned PK_LEND_US = 250;				// blue with an interrupt of its own is looked at again this often

const uint32_t PK_DURATION_FOREVER = 0x7fffffff;
const uint32_t PK_PROCESS_TERMINATED = 2;		// PkObj::process.flags
const uint32_t PK_EVENT_SWI = 0x10;				// PkObj::event.swi: the group interrupts the 68k, at the level in the low 4 bits

struct PkMsg { uint32_t w[3]; };

// What a timer or a notification posts to: a queue with its message, a
// semaphore and an event group with its flags, one of each at most
struct PkNotify {
	uint32_t queue, msg[3], sem, event, flags;
};

// One kernel object
struct PkObj {
	int cls;
	uint32_t owner;									// the process that made it
	union {
		uint32_t raw[4];
		struct { uint32_t flags; } process;			// PK_PROCESS_TERMINATED
		struct { uint32_t process, unused[2], label; } task;	// label: MPCall 63, sc -2
		struct { uint32_t maximum, value; } sem;
		struct { uint32_t depth, owner, key; } crit;	// owner: a task
		struct { uint32_t reserve; } queue;
		struct { uint32_t flags, swi; } event;		// pending flags; PK_EVENT_SWI | level (MPCall 54)
		struct { uint32_t base, length, pte, provider; } area;
	};
	PkNotify notify;								// timers and notifications
	bool keep;										// timers: it stays once it has fired
	uint64_t due, armed;							// timers: when it fires (time base, 0: not armed), and was armed for
	std::deque<PkMsg> msgs;							// queues
};

// A task's registers while it does not run. The host fills and reads all
// of it; the kernel touches only gpr, cr, lr and pc.
struct PkRegs {
	uint32_t gpr[32];
	uint64_t fpr[32];
	struct { uint64_t q[2]; } vr[32];
	uint32_t cr, xer, vscr, vrsave, fpscr, lr, ctr, pc;
};

enum PkTaskState { T_CREATED, T_READY, T_RUNNING, T_WAITING, T_DELAYED };

struct PkTask {
	uint32_t id;
	PkTaskState state;		// T_WAITING: it is in the wait table, with what it waits on
	PkRegs regs;
	uint64_t wait_due;		// T_DELAYED: when the delay ends (time base)
	uint32_t entry, toc, r12, lr0, term_q;
	uint32_t weight;		// MPSetTaskWeight
	uint64_t turn;			// T_READY: its place in the queue; the lowest runs first
	bool fresh;				// T_READY: it was blocked and has not run since: before those that were not
	uint64_t left;			// T_READY: what is left of the slice blue took it from; 0 for a whole one
};

// What a call did: DONE, the caller goes on after it with its results in
// r3-r10; SWITCHED, other registers are live now (or the caller's own again,
// after a sleep); UNKNOWN, there is no such service
enum PkCall { CALL_UNKNOWN, CALL_DONE, CALL_SWITCHED };

/*
 *  What the kernel needs from the machine it runs on
 */

class PkHost {
public:
	virtual ~PkHost() {}

	// The CPU: the live general registers, the pc of the call being
	// answered, and all registers out to and in from a task's record
	virtual uint32_t *gpr(void) = 0;
	virtual uint32_t pc(void) = 0;
	virtual void save_regs(PkRegs &to, uint32_t resume_pc) = 0;
	virtual void load_regs(const PkRegs &from) = 0;
	// Interrupt bits for the emulator's CR. False while it cannot take
	// them (an alternate context runs): they are offered again later.
	virtual bool post_cr(uint32_t bits) = 0;

	// Guest memory, big-endian (the emulator's context block and KernelData)
	virtual uint32_t read32(uint32_t addr) = 0;
	virtual void write32(uint32_t addr, uint32_t value) = 0;
	// The guest's RAM: where it starts (RAMBase: 0 on Windows, 256 MB where
	// the build addresses guest memory directly), and its size
	virtual uint32_t ram_base(void) = 0;
	virtual uint32_t ram_size(void) = 0;

	// Time: the guest's time base and its rate, never 0, and the host's
	// clock in microseconds
	virtual uint64_t timebase(void) = 0;
	virtual uint64_t timebase_hz(void) = 0;
	virtual uint64_t usec(void) = 0;
	// The emulation thread sleeps until a kick from another thread, or for
	// usec microseconds unless forever. True if a kick ended it.
	virtual bool sleep(bool forever, uint64_t usec) = 0;
	// A host interrupt nobody has taken yet
	virtual bool host_interrupt(void) = 0;

	// Sharing the CPU. alarm: bring an interrupt, and with it a call of
	// PkMp::timeslice, when the time base reaches due at the latest; 0
	// takes the request back. Only the last request counts.
	virtual void alarm(uint64_t due) = 0;
	// May blue lose the CPU to an MP task where it is now? Not inside a
	// call of the emulator's own (an EmulOp, a native routine) and not
	// while the 68k masks interrupts or handles one.
	virtual bool blue_preemptible(void) = 0;

	virtual void log(const char *fmt, ...) = 0;
};

class PkMp {
public:
	explicit PkMp(PkHost &host);

	// As at power-on: no tasks, and only the objects the system starts with
	void reset(void);

	// MP service sel (sc N, or KCall 8 with N in r0)
	PkCall call(uint32_t sel);

	// Fire due timers and end waits and delays whose time is up
	void poll_timers(void);

	// Interrupts for the emulator: bits posted for its CR, by an event
	// group with an SWI level or by the host's interrupt, and handed over
	// when blue runs and the host can take them
	void post_interrupt(uint32_t cr_bits) { swi_cr |= cr_bits; }
	uint32_t posted_interrupts(void) const { return swi_cr; }
	void deliver_interrupts(void);
	// A host interrupt was taken: blue gets a full pass over what it
	// brought before a wait of its may sleep again
	void host_interrupt_taken(void) { watch.clear(); }

	// An interrupt came (irq: with something for the 68k that it has not
	// taken yet), or the alarm. The slices are shared out here: see the
	// top of this file. True if other registers are live now; they are
	// loaded with the pc to go on at.
	bool timeslice(bool irq);
	// Slices on or off (the default: on), and the slice of weight 100
	void set_preempt(bool on) { preempt = on; }
	bool preempts(void) const { return preempt; }
	void set_slice_ms(unsigned ms) { slice_ms = ms < 1 ? 1 : ms > 1000 ? 1000 : ms; }
	unsigned slice_length_ms(void) const { return slice_ms; }
	// The time asked of PkHost::alarm has come: timeslice() has work
	bool alarm_passed(void) const { return alarm_due != 0 && host.timebase() >= alarm_due; }
	// Blue was switched out by timeslice() or its own yield and can run
	bool blue_waits_its_turn(void) const { return blue_ready; }

	// The task whose registers are live: PK_BLUE or an MP task
	uint32_t current(void) const { return cur; }
	uint32_t current_label(void) const;
	// Where blue goes on when it runs again (it was switched out)
	void set_blue_pc(uint32_t pc) { blue_regs.pc = pc; }

	// What ended blue's sleeps, and how the emulation thread slept (PK_STATS)
	enum { WAKE_IRQ, WAKE_POST, WAKE_TIME, WAKE_SWI, WAKE_KINDS };
	struct Stats {
		unsigned long first;			// refused waits answered at once
		unsigned long sleeps;			// refused waits that slept
		unsigned long delays;			// MPDelayUntilSys and yields that slept
		unsigned long wakes[WAKE_KINDS];
		unsigned long host_sleeps;		// times the emulation thread went to sleep
		unsigned long long slept_us;
		unsigned long long longest_us;	// the longest single sleep
		unsigned long over_1s;			// sleeps over a second: with the 60 Hz tick, none
		unsigned long early;			// sleeps a kick ended within 50 us: it came while blue ran
		unsigned long task_preempts;	// MP tasks blue took the CPU from (an interrupt, or its wait ended)
		unsigned long task_slices;		// MP tasks whose slice ended with another to run
		unsigned long blue_slices;		// blue's slices that ended with an MP task to run
		unsigned long blue_lends;		// times blue, switched out, got the CPU for an interrupt
		unsigned long blue_held;		// times blue kept the CPU past its slice: it was not preemptible
	};
	Stats stats;

	// The check of PK_STATS and the tests: every waiting task is in the
	// wait table and no other, and nothing waits on an object that has
	// something for it (a missed wake). Each fault is a PK-CHECK line on
	// err; returns how many.
	struct TaskCounts { unsigned waiting, delayed, ready; };
	unsigned check(TaskCounts &n, FILE *err) const;

	// For the tests
	const PkObj *object(uint32_t id) const;
	const PkTask *task(uint32_t id) const;
	size_t object_count(void) const { return objs.size(); }
	size_t task_count(void) const { return tasks.size(); }
	const PkWaitTable &wait_table(void) const { return waits; }
	// Would blue's wait on the object be met now?
	bool has_something(uint32_t id) const;

private:
	typedef PkCall (PkMp::*ServiceFn)(uint32_t *g, int arg);
	struct Service {
		uint32_t sel;
		ServiceFn fn;
		int arg;
	};
	static const Service services[];
	static const Service *find_service(uint32_t sel);

	// Objects
	uint32_t cur_process(void) const;
	uint32_t make_id(int cls);
	PkObj *lookup(uint32_t id, int cls);
	uint64_t duration_due(uint32_t dur);
	bool watch_has_something(void) const;

	// Posts
	PkTask *first_waiter(uint32_t id);
	void make_ready(PkTask *t, uint32_t r3);
	void make_ready_id(uint32_t tid, uint32_t r3);
	void queue_notify(uint32_t qid, PkObj *q, const PkMsg &m);
	void sem_signal(uint32_t sid, PkObj *s);
	void set_event(uint32_t evid, PkObj *e, uint32_t flags);
	void post_swi(uint32_t evid, PkObj *e);
	void retire_swi(uint32_t evid, PkObj *e);
	void fire(const PkNotify &n);

	// The scheduler
	uint64_t next_due(bool with_blue = true) const;
	PkTask *next_ready(void);
	int blue_wake_reason(uint64_t now) const;
	void idle_sleep(uint64_t now);
	void schedule(void);
	void schedule_as_before(void);
	uint64_t slice_of(uint32_t weight) const;
	bool others_ready(void);
	void set_alarm(void);
	void run_task(PkTask *t);
	void blue_runs(void);
	void wake_blue(int why);
	void resume_blue(void);
	void lend_blue(void);
	void task_out(PkTask &t, uint32_t pc, bool end_of_queue);
	void blue_out(uint32_t pc, bool end_of_queue);
	PkCall after_call(void);
	void blue_sleep(uint32_t pc, uint64_t due);
	void task_wait(uint32_t id, uint64_t due, PkTaskState st);
	PkCall wait_or_refuse(uint32_t id, uint32_t dur);

	// The services (pk_mp_calls.cpp)
	PkCall mp_nothing(uint32_t *g, int);
	PkCall mp_processors(uint32_t *g, int);
	PkCall mp_create_process(uint32_t *g, int);
	PkCall mp_terminate_process(uint32_t *g, int);
	PkCall mp_delete_process(uint32_t *g, int);
	PkCall mp_set_blue_process(uint32_t *g, int);
	PkCall mp_create_task(uint32_t *g, int);
	PkCall mp_start_task(uint32_t *g, int);
	PkCall mp_terminate_task(uint32_t *g, int);
	PkCall mp_is_blue(uint32_t *g, int);
	PkCall mp_current_task(uint32_t *g, int);
	PkCall mp_yield(uint32_t *g, int);
	PkCall mp_set_task_weight(uint32_t *g, int);
	PkCall mp_delay_until(uint32_t *g, int blue_may);
	PkCall mp_set_task_label(uint32_t *g, int);
	PkCall mp_set_task_type(uint32_t *g, int);
	PkCall mp_create(uint32_t *g, int cls);
	PkCall mp_delete_waitable(uint32_t *g, int cls);
	PkCall mp_notify_queue(uint32_t *g, int);
	PkCall mp_wait_on_queue(uint32_t *g, int);
	PkCall mp_set_queue_reserve(uint32_t *g, int);
	PkCall mp_create_semaphore(uint32_t *g, int);
	PkCall mp_signal_semaphore(uint32_t *g, int);
	PkCall mp_wait_on_semaphore(uint32_t *g, int);
	PkCall mp_enter_critical_region(uint32_t *g, int);
	PkCall mp_exit_critical_region(uint32_t *g, int);
	PkCall mp_set_event(uint32_t *g, int);
	PkCall mp_wait_for_event(uint32_t *g, int);
	PkCall mp_set_swi_event(uint32_t *g, int);
	PkCall mp_set_notify_target(uint32_t *g, int cls);
	PkCall mp_arm_timer(uint32_t *g, int);
	PkCall mp_cancel_timer(uint32_t *g, int);
	PkCall mp_delete_timer(uint32_t *g, int);
	PkCall mp_cause_notification(uint32_t *g, int);
	PkCall mp_notification_params(uint32_t *g, int);
	PkCall mp_get_next_id(uint32_t *g, int);
	PkCall mp_get_next_owned_id(uint32_t *g, int);
	PkCall mp_get_next_cpu_id(uint32_t *g, int);
	PkCall mp_cpu_plugin(uint32_t *g, int);
	PkCall mp_create_area(uint32_t *g, int);
	PkCall mp_set_area_backing(uint32_t *g, int);
	PkCall mp_area_info(uint32_t *g, int);
	PkCall mp_area_from_address(uint32_t *g, int);
	PkCall mp_map_pages(uint32_t *g, int map);
	PkCall mp_get_page_age(uint32_t *g, int);
	PkCall mp_find_victim_page(uint32_t *g, int);

	PkHost &host;
	std::map<uint32_t, PkObj> objs;
	std::map<uint32_t, PkTask> tasks;
	uint32_t next_index;
	uint32_t cur;				// task whose registers are live; 0 while nobody's are
	PkRegs blue_regs;			// blue's, while an MP task runs
	PkWaitTable waits;			// the MP tasks that wait, per object
	PkBlueWatch watch;			// objects that had nothing for blue since it last slept
	uint64_t blue_due;			// blue's delay or wait ends (time base), or PK_NEVER
	bool blue_wake;				// an interrupt was posted for the emulator while blue slept
	bool kicked;				// a kick ended a sleep and blue has not run since
	uint32_t blue_pid;
	uint32_t last_run;
	uint32_t swi_cr;			// interrupt CR bits for the emulator

	// Sharing the CPU
	bool preempt;				// slices are on; survives reset()
	unsigned slice_ms;			// the slice of weight 100; survives reset()
	uint64_t slice_end;			// when the running one's slice ends
	uint64_t hold;				// blue kept the CPU past that: how long until the next look
	bool contended;				// blue runs and its slice counts: a task is ready
	uint64_t turn_next;			// the next place at the end of the queue
	uint32_t blue_weight;
	bool blue_ready;			// blue was switched out where it ran and can go on (it does not sleep)
	uint64_t blue_turn, blue_left;	// as PkTask's, while blue_ready
	bool blue_lent;				// blue runs for an interrupt, out of turn
	uint64_t alarm_due;			// the last request to PkHost::alarm
};

#endif
