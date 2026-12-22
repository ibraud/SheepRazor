/*
 *  pk_mp.cpp - the pseudo-kernel's MP objects and its scheduler (see pk_mp.h)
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

#include <string.h>
#include <vector>

#include "pk_mp.h"
#include "pk_layout.h"

const uint64_t PK_NEVER = ~(uint64_t)0;		// blue_due: no time ends blue's sleep

PkMp::PkMp(PkHost &host_) : host(host_)
{
	memset(&blue_regs, 0, sizeof(blue_regs));
	memset(&stats, 0, sizeof(stats));
	reset();
}

void PkMp::reset(void)
{
	objs.clear();
	tasks.clear();
	next_index = 0x1a;
	cur = PK_BLUE;
	waits.clear();
	watch.clear();
	blue_due = 0;
	blue_wake = false;
	kicked = false;
	blue_pid = PK_PROCESS;
	last_run = 0;
	swi_cr = 0;

	PkObj o = PkObj();
	o.cls = ID_PROCESS; o.owner = PK_PROCESS;
	objs[PK_PROCESS] = o;
	o = PkObj();
	o.cls = ID_TASK; o.owner = PK_PROCESS; o.task.process = PK_PROCESS;
	objs[PK_BLUE] = o;
	o = PkObj();
	o.cls = ID_AREA; o.owner = PK_PROCESS;
	objs[PK_RAM_AREA] = o;
	o = PkObj();
	o.cls = ID_QUEUE; o.owner = PK_PROCESS;
	objs[PK_PAGE_QUEUE] = o;
}


/*
 *  Objects
 */

uint32_t PkMp::cur_process(void) const
{
	if (cur == PK_BLUE)
		return blue_pid;
	std::map<uint32_t, PkObj>::const_iterator it = objs.find(cur);
	return it != objs.end() ? it->second.task.process : PK_PROCESS;
}

uint32_t PkMp::make_id(int cls)
{
	PkObj o = PkObj();
	o.cls = cls;
	o.owner = cur_process();
	// The index is 16 bits and never reused, so after 65536 objects it wraps:
	// skip the IDs that are still in use, or the new object replaces a live one
	uint32_t id = 0;
	for (unsigned tries = 0; tries < 0x10000; tries++) {
		id = (next_index++ << 16) | 1;
		if (!objs.count(id))
			break;
	}
	objs[id] = o;
	return id;
}

PkObj *PkMp::lookup(uint32_t id, int cls)
{
	std::map<uint32_t, PkObj>::iterator it = objs.find(id);
	return (it == objs.end() || it->second.cls != cls) ? NULL : &it->second;
}

const PkObj *PkMp::object(uint32_t id) const
{
	std::map<uint32_t, PkObj>::const_iterator it = objs.find(id);
	return it == objs.end() ? NULL : &it->second;
}

const PkTask *PkMp::task(uint32_t id) const
{
	std::map<uint32_t, PkTask>::const_iterator it = tasks.find(id);
	return it == tasks.end() ? NULL : &it->second;
}

uint32_t PkMp::current_label(void) const
{
	const PkObj *t = object(cur);
	return (t && t->cls == ID_TASK) ? t->task.label : 0;
}

// Duration: 0x7fffffff for ever, > 0 milliseconds, < 0 minus microseconds
uint64_t PkMp::duration_due(uint32_t dur)
{
	if (dur == PK_DURATION_FOREVER)
		return 0;
	const int32_t d = (int32_t)dur;
	const uint64_t tps = host.timebase_hz();
	const uint64_t ticks = d >= 0 ? (uint64_t)d * tps / 1000 : (uint64_t)(-(int64_t)d) * tps / 1000000;
	return host.timebase() + (ticks ? ticks : 1);
}

// Would blue's wait on the object be met now? Also true once the object is
// gone, so that blue asks again and gets its error. This is what a post
// leaves behind when no MP task took it, so blue's sleep tests it and
// needs no word from each place that posts.
bool PkMp::has_something(uint32_t id) const
{
	std::map<uint32_t, PkObj>::const_iterator it = objs.find(id);
	if (it == objs.end())
		return true;
	const PkObj &o = it->second;
	switch (o.cls) {
	case ID_QUEUE:		return !o.msgs.empty();
	case ID_SEMAPHORE:	return (int32_t)o.sem.value > 0;
	case ID_EVENT:		return o.event.flags != 0;
	case ID_CRITICAL:	return o.crit.depth == 0;
	}
	return true;
}

bool PkMp::watch_has_something(void) const
{
	for (int i = 0; i < watch.count(); i++)
		if (has_something(watch.at(i)))
			return true;
	return false;
}


/*
 *  Posts: what a queue, a semaphore or an event group is given goes to the
 *  task that has waited longest, or stays in the object
 */

// The longest-waiting task of the object, NULL for none
PkTask *PkMp::first_waiter(uint32_t id)
{
	for (;;) {
		const uint32_t tid = waits.first(id);
		if (tid == 0)
			return NULL;
		std::map<uint32_t, PkTask>::iterator it = tasks.find(tid);
		if (it != tasks.end())
			return &it->second;
		waits.remove(tid);		// a task that is gone; MPTerminateTask removes them
	}
}

// The task's wait or delay is over, for whatever reason
void PkMp::make_ready(PkTask *t, uint32_t r3)
{
	waits.remove(t->id);
	t->regs.gpr[3] = r3;
	t->state = T_READY;
	t->wait_due = 0;
}

void PkMp::make_ready_id(uint32_t tid, uint32_t r3)
{
	std::map<uint32_t, PkTask>::iterator it = tasks.find(tid);
	if (it != tasks.end())
		make_ready(&it->second, r3);
}

void PkMp::queue_notify(uint32_t qid, PkObj *q, const PkMsg &m)
{
	if (PkTask *t = first_waiter(qid)) {
		t->regs.gpr[4] = m.w[0];
		t->regs.gpr[5] = m.w[1];
		t->regs.gpr[6] = m.w[2];
		make_ready(t, 0);
		return;
	}
	q->msgs.push_back(m);
}

void PkMp::sem_signal(uint32_t sid, PkObj *s)
{
	if (PkTask *t = first_waiter(sid)) {
		make_ready(t, 0);
		return;
	}
	if (s->sem.value < s->sem.maximum)
		s->sem.value++;
}

void PkMp::set_event(uint32_t evid, PkObj *e, uint32_t flags)
{
	e->event.flags |= flags;
	if (PkTask *t = first_waiter(evid)) {
		t->regs.gpr[4] = e->event.flags;
		e->event.flags = 0;
		make_ready(t, 0);
	}
	if (e->event.swi & PK_EVENT_SWI)
		post_swi(evid, e);
}

// The highest level that has an event group posted in the table, 0 for none
static uint32_t highest_swi_level(PkHost &host, uint32_t tbl)
{
	uint32_t hi = 7;
	while (hi > 0 && host.read32(tbl + 4 * hi) == 0)
		hi--;
	return hi;
}

// An event group with an SWI level (MPSetSWIEvent) interrupts the 68k:
// its ID goes into ECB+0xd0, or with a level table (EDP offset at
// ECB+0xc8) into the level's cell and the highest level into ECB+0xd0;
// then the emulator gets the CR bits PostIntMask & ClearIntMask.
void PkMp::post_swi(uint32_t evid, PkObj *e)
{
	const uint32_t off = host.read32(PK_ECB_SWI_TABLE);
	const uint32_t level = e->event.swi & 0xf;
	if (off == 0) {
		if (host.read32(PK_ECB_SWI) != 0)
			return;
		host.write32(PK_ECB_SWI, evid);
	} else {
		const uint32_t tbl = PK_EDP + off;
		if (host.read32(tbl + 4 * level) != 0)
			return;
		host.write32(tbl + 4 * level, evid);
		if (level < highest_swi_level(host, tbl))
			return;
		host.write32(PK_ECB_SWI, level);
	}
	swi_cr |= host.read32(PK_KDP_POST_INT_MASK) & host.read32(PK_KDP_CLEAR_INT_MASK);
	// The emulator has an interrupt to take. Asleep, blue is woken for it;
	// running, it gets a full pass before a wait may sleep again.
	if (cur != PK_BLUE)
		blue_wake = true;
	else
		watch.clear();
}

// MPWaitForEvent on an SWI group takes the posted level back
void PkMp::retire_swi(uint32_t evid, PkObj *e)
{
	const uint32_t off = host.read32(PK_ECB_SWI_TABLE);
	if (off == 0) {
		if (host.read32(PK_ECB_SWI) == evid)
			host.write32(PK_ECB_SWI, 0);
		return;
	}
	const uint32_t tbl = PK_EDP + off;
	const uint32_t level = e->event.swi & 0xf;
	if (host.read32(tbl + 4 * level) != evid)
		return;
	host.write32(tbl + 4 * level, 0);
	host.write32(PK_ECB_SWI, highest_swi_level(host, tbl));
}

// A timer that is due, or a notification that is caused: each of its
// targets that still exists gets its post. n is a copy: the timer may be
// gone already.
void PkMp::fire(const PkNotify &n)
{
	PkMsg m;
	memcpy(m.w, n.msg, sizeof(m.w));
	if (PkObj *q = lookup(n.queue, ID_QUEUE))
		queue_notify(n.queue, q, m);
	if (PkObj *s = lookup(n.sem, ID_SEMAPHORE))
		sem_signal(n.sem, s);
	if (PkObj *e = lookup(n.event, ID_EVENT))
		set_event(n.event, e, n.flags);
}

// Fire due timers and end timed-out waits
void PkMp::poll_timers(void)
{
	const uint64_t now = host.timebase();
	for (std::map<uint32_t, PkObj>::iterator it = objs.begin(); it != objs.end(); ) {
		PkObj &t = it->second;
		if (t.cls != ID_TIMER || !t.due || now < t.due) {
			++it;
			continue;
		}
		t.due = 0;
		const PkNotify n = t.notify;
		const bool keep = t.keep;
		std::map<uint32_t, PkObj>::iterator fired = it++;
		if (!keep)
			objs.erase(fired);
		fire(n);
	}
	const std::vector<uint32_t> late = waits.expire(now);
	for (size_t i = 0; i < late.size(); i++)
		make_ready_id(late[i], (uint32_t)kMPTimeoutErr);
	for (std::map<uint32_t, PkTask>::iterator it = tasks.begin(); it != tasks.end(); ++it) {
		PkTask &t = it->second;
		if (t.state == T_DELAYED && now >= t.wait_due)
			make_ready(&t, 0);
	}
}

// The emulator takes posted interrupts from its CR, in blue's system context
void PkMp::deliver_interrupts(void)
{
	if (swi_cr == 0 || cur != PK_BLUE)
		return;
	if (host.post_cr(swi_cr))
		swi_cr = 0;
}


/*
 *  The scheduler
 */

// The first time something is due that schedule() must be awake for: the
// end of blue's delay or wait, an armed timer, the end of a task's wait or
// delay. PK_NEVER for none.
uint64_t PkMp::next_due(void) const
{
	uint64_t due = blue_due;
	const uint64_t w = waits.next_due();
	if (w && w < due)
		due = w;
	for (std::map<uint32_t, PkObj>::const_iterator it = objs.begin(); it != objs.end(); ++it)
		if (it->second.cls == ID_TIMER && it->second.due && it->second.due < due)
			due = it->second.due;
	for (std::map<uint32_t, PkTask>::const_iterator it = tasks.begin(); it != tasks.end(); ++it)
		if (it->second.state == T_DELAYED && it->second.wait_due < due)
			due = it->second.wait_due;
	return due;
}

// The ready tasks take turns: the first one after the last that ran
PkTask *PkMp::next_ready(void)
{
	std::map<uint32_t, PkTask>::iterator it = tasks.upper_bound(last_run);
	for (int pass = 0; pass < 2; pass++) {
		for (; it != tasks.end(); ++it)
			if (it->second.state == T_READY)
				return &it->second;
		it = tasks.begin();
	}
	return NULL;
}

// What ends blue's sleep now (a WAKE_ value), -1 for nothing.
// A host interrupt (ADB motion and buttons, the 60 Hz tick) is taken only
// when the CPU loop runs, so blue goes back to it. Blue's callers check
// the time and their objects again.
int PkMp::blue_wake_reason(uint64_t now) const
{
	if (kicked || host.host_interrupt())
		return WAKE_IRQ;
	if (blue_wake)
		return WAKE_SWI;
	if (watch_has_something())
		return WAKE_POST;
	if (now >= blue_due)
		return WAKE_TIME;
	return -1;
}

// Nothing can run. Sleep until the first thing is due, rounded up so that
// it is due on waking; a kick ends the sleep. An hour at most at a time,
// then look again: that wakes nobody.
void PkMp::idle_sleep(uint64_t now)
{
	const uint64_t tps = host.timebase_hz();
	const uint64_t due = next_due();
	const bool forever = due == PK_NEVER;
	uint64_t usec = 0;
	if (!forever) {
		const uint64_t left = due > now ? due - now : 0;
		usec = left > 3600 * tps ? (uint64_t)3600 * 1000000 : (left * 1000000 + tps - 1) / tps;
	}
	const uint64_t t0 = host.usec();
	if (host.sleep(forever, usec))
		kicked = true;
	const uint64_t dt = host.usec() - t0;
	stats.host_sleeps++;
	stats.slept_us += dt;
	if (dt > stats.longest_us)
		stats.longest_us = dt;
	if (dt > 1000000)
		stats.over_1s++;
	if (kicked && dt < 50)
		stats.early++;
}

// Run the next ready MP task, else blue once something ends its sleep:
// - an interrupt from the host (a kick, or a flag nobody has taken yet);
// - an interrupt posted for the emulator by a task or a timer;
// - one of the objects blue watches has something for it, or is gone;
// - blue's time (blue_due) is up.
// With nothing to run this is the machine's idle loop, and it sleeps until
// the first time anything is due, or a kick.
void PkMp::schedule(void)
{
	for (;;) {
		poll_timers();
		if (PkTask *next = next_ready()) {
			last_run = next->id;
			next->state = T_RUNNING;
			host.load_regs(next->regs);
			cur = next->id;
			return;
		}
		const uint64_t now = host.timebase();
		const int why = blue_wake_reason(now);
		if (cur == PK_BLUE || why >= 0) {
			if (why >= 0)
				stats.wakes[why]++;
			blue_wake = false;
			kicked = false;
			watch.clear();
			blue_due = 0;
			if (cur != PK_BLUE) {
				host.load_regs(blue_regs);
				cur = PK_BLUE;
			}
			deliver_interrupts();
			return;
		}
		idle_sleep(now);
	}
}

// Blue sleeps until due (MPDelayUntilSys, MPYieldWithHint) and resumes at pc.
// A delay returns after 2 s at most; its callers check the time again.
void PkMp::blue_sleep(uint32_t pc, uint64_t due)
{
	const uint64_t cap = host.timebase() + 2 * host.timebase_hz();
	host.gpr()[3] = 0;
	host.save_regs(blue_regs, pc);
	blue_due = due < cap ? due : cap;
	cur = 0;			// nobody's registers are live
	stats.delays++;
	schedule();
}

// The running MP task waits on an object, delays or yields; whoever wakes
// it fills in its results. It resumes after its sc.
void PkMp::task_wait(uint32_t id, uint64_t due, PkTaskState st)
{
	PkTask &t = tasks[cur];
	host.save_regs(t.regs, host.pc() + 4);
	t.state = st;
	t.wait_due = 0;
	if (st == T_WAITING)
		waits.add(id, t.id, due);	// due 0: for ever
	else if (st == T_DELAYED)
		t.wait_due = due;
	cur = 0;
	schedule();
}

// A wait that cannot be met at once. An MP task with a duration waits in
// the wait table. Blue gets kMPTimeoutErr for a zero duration (a poll) and
// kMPBlueBlockingErr for any other; what differs is when:
// - the first time since blue last slept that this object has nothing for
//   it, at once;
// - asked again with nothing changed since, after a sleep that ends when a
//   watched object has something or is gone, when an interrupt comes, or
//   when the caller's duration is up. A zero duration has no time that ends
//   the sleep, and neither has kDurationForever.
// Polls in a loop used to return at once and spun a host core (the
// MPWaitOnQueue/MPWaitOnSemaphore loop with duration 0 in the 2026-12-19
// traces), and then slept 1 ms at a time.
PkCall PkMp::wait_or_refuse(uint32_t id, uint32_t dur)
{
	uint32_t *g = host.gpr();
	if (cur == PK_BLUE) {
		g[3] = (uint32_t)(dur == 0 ? kMPTimeoutErr : kMPBlueBlockingErr);
		if (!watch.add(id)) {
			stats.first++;
			return CALL_DONE;
		}
		stats.sleeps++;
		host.save_regs(blue_regs, host.pc() + 4);
		const uint64_t due = (dur == 0 || dur == PK_DURATION_FOREVER) ? 0 : duration_due(dur);
		blue_due = due ? due : PK_NEVER;
		cur = 0;			// nobody's registers are live
		schedule();			// loads blue's registers, with the result, on return
		return CALL_SWITCHED;
	}
	if (dur == 0) {
		g[3] = (uint32_t)kMPTimeoutErr;
		return CALL_DONE;
	}
	task_wait(id, duration_due(dur), T_WAITING);
	return CALL_SWITCHED;
}


/*
 *  The check
 */

unsigned PkMp::check(TaskCounts &n, FILE *err) const
{
	unsigned bad = 0;
	n.waiting = n.delayed = n.ready = 0;
	for (std::map<uint32_t, PkTask>::const_iterator it = tasks.begin(); it != tasks.end(); ++it) {
		const PkTask &t = it->second;
		n.waiting += t.state == T_WAITING;
		n.delayed += t.state == T_DELAYED;
		n.ready += t.state == T_READY;
		if ((t.state == T_WAITING) != (waits.object_of(t.id) != 0)) {
			fprintf(err, "PK-CHECK: task %08x state %d, wait table says object %08x\n", t.id, (int)t.state, waits.object_of(t.id));
			bad++;
		}
	}
	if (!waits.consistent() || waits.size() != n.waiting) {
		fprintf(err, "PK-CHECK: wait table holds %u waiters, %u tasks wait\n", (unsigned)waits.size(), n.waiting);
		bad++;
	}
	const std::vector<uint32_t> waited = waits.objects();
	for (size_t i = 0; i < waited.size(); i++)
		if (has_something(waited[i])) {
			const PkObj *o = object(waited[i]);
			fprintf(err, "PK-CHECK: missed wake: task %08x waits on %08x (class %d), which has something\n",
				waits.first(waited[i]), waited[i], o ? o->cls : 0);
			bad++;
		}
	return bad;
}
