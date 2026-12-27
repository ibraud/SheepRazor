/*
 *  pk_mp_calls.cpp - the pseudo-kernel's MP services, by selector (see pk_mp.h)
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

/*
 *  The services (sc N, or KCall 8 with N in r0). g is the caller's r0-r31;
 *  every service leaves its status in r3.
 */

const PkMp::Service PkMp::services[] = {
	{3, &PkMp::mp_processors, 0},				// MPProcessors
	{4, &PkMp::mp_create_process, 0},			// MPCreateProcess -> r5
	{5, &PkMp::mp_terminate_process, 0},		// MPTerminateProcess
	{6, &PkMp::mp_delete_process, 0},			// MPDeleteProcess
	{7, &PkMp::mp_create_task, 0},				// MPCreateTask
	{8, &PkMp::mp_start_task, 0},				// start a task
	{9, &PkMp::mp_terminate_task, 0},			// MPTerminateTask
	{10, &PkMp::mp_nothing, 0},					// after a task's end
	{11, &PkMp::mp_is_blue, 0},					// is task r3 the blue task
	{12, &PkMp::mp_current_task, 0},			// MPCurrentTaskID
	{13, &PkMp::mp_yield, 0},					// MPYieldWithHint
	{14, &PkMp::mp_set_task_weight, 0},			// MPSetTaskWeight
	{15, &PkMp::mp_create, ID_QUEUE},			// MPCreateQueue -> r4
	{16, &PkMp::mp_delete_waitable, ID_QUEUE},	// MPDeleteQueue
	{17, &PkMp::mp_notify_queue, 0},			// MPNotifyQueue
	{18, &PkMp::mp_wait_on_queue, 0},			// MPWaitOnQueue
	{20, &PkMp::mp_create_semaphore, 0},		// MPCreateSemaphore
	{21, &PkMp::mp_delete_waitable, ID_SEMAPHORE},	// MPDeleteSemaphore
	{22, &PkMp::mp_signal_semaphore, 0},		// MPSignalSemaphore
	{23, &PkMp::mp_wait_on_semaphore, 0},		// MPWaitOnSemaphore
	{25, &PkMp::mp_create, ID_CRITICAL},		// MPCreateCriticalRegion -> r4
	{26, &PkMp::mp_delete_waitable, ID_CRITICAL},	// MPDeleteCriticalRegion
	{27, &PkMp::mp_enter_critical_region, 0},	// MPEnterCriticalRegion
	{28, &PkMp::mp_exit_critical_region, 0},	// MPExitCriticalRegion
	{30, &PkMp::mp_set_notify_target, ID_TIMER},	// MPSetTimerNotify
	{31, &PkMp::mp_arm_timer, 0},				// MPArmTimer
	{32, &PkMp::mp_cancel_timer, 0},			// MPCancelTimer
	{33, &PkMp::mp_delay_until, 0},				// MPDelayUntil (MP tasks)
	{37, &PkMp::mp_get_next_id, 0},				// MPGetNextID
	{39, &PkMp::mp_set_queue_reserve, 0},		// MPSetQueueReserve
	{40, &PkMp::mp_create, ID_TIMER},			// MPCreateTimer -> r4
	{41, &PkMp::mp_delete_timer, 0},			// MPDeleteTimer
	{46, &PkMp::mp_cpu_plugin, 0},				// MPCpuPlugin
	{49, &PkMp::mp_create, ID_EVENT},			// MPCreateEvent -> r4
	{50, &PkMp::mp_delete_waitable, ID_EVENT},	// MPDeleteEvent
	{51, &PkMp::mp_set_event, 0},				// MPSetEvent
	{52, &PkMp::mp_wait_for_event, 0},			// MPWaitForEvent
	{54, &PkMp::mp_set_swi_event, 0},			// MPSetSWIEvent
	{55, &PkMp::mp_delay_until, 1},				// MPDelayUntilSys
	{58, &PkMp::mp_nothing, 0},					// Not documented (NKMPCalls.s names it MPCall_58 but has no handler).
												// Met with noErr and no results, as 59 is; a guess, see PLAN.md
	{59, &PkMp::mp_nothing, 0},					// a queue ID for the processor's records
	{62, &PkMp::mp_get_next_cpu_id, 0},			// MPGetNextCpuID
	{63, &PkMp::mp_set_task_label, 0},			// a task's label
	{64, &PkMp::mp_create, ID_NOTIFY},			// MPCreateNotification -> r4
	{65, &PkMp::mp_delete_waitable, ID_NOTIFY},	// MPDeleteNotification
	{66, &PkMp::mp_set_notify_target, ID_NOTIFY},	// MPModifyNotification
	{67, &PkMp::mp_cause_notification, 0},		// MPCauseNotification
	{72, &PkMp::mp_create_area, 0},				// MPCreateArea
	{77, &PkMp::mp_set_area_backing, 0},		// MPSetAreaBackingProvider
	{78, &PkMp::mp_area_info, 0},				// area information
	{80, &PkMp::mp_area_from_address, 0},		// MPGetAreaFromAddress
	{82, &PkMp::mp_nothing, 0},					// MPRegisterAger
	{85, &PkMp::mp_map_pages, 1},				// MPMapPage
	{86, &PkMp::mp_map_pages, 0},				// MPUnmapPages
	{93, &PkMp::mp_get_page_age, 0},			// MPGetPageAge
	{94, &PkMp::mp_nothing, 0},					// MPSetPageAge
	{95, &PkMp::mp_find_victim_page, 0},		// MPFindVictimPage
	{99, &PkMp::mp_set_blue_process, 0},		// MPSetBlueProcessID
	{100, &PkMp::mp_nothing, 0},				// MPGetFreePageCount
	{116, &PkMp::mp_get_next_owned_id, 0},		// next ID of a class owned by a process
	{126, &PkMp::mp_set_task_type, 0},			// MPSetTaskType
	{128, &PkMp::mp_notification_params, 0},	// notification parameters
	{132, &PkMp::mp_nothing, 0},				// clock drift correction: the host timebase has none
};

// The table is in selector order
const PkMp::Service *PkMp::find_service(uint32_t sel)
{
	size_t lo = 0, hi = sizeof(services) / sizeof(services[0]);
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		if (services[mid].sel == sel)
			return &services[mid];
		if (services[mid].sel < sel)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

PkCall PkMp::call(uint32_t sel)
{
	poll_timers();
	const Service *s = find_service(sel);
	if (!s)
		return CALL_UNKNOWN;
	const PkCall done = (this->*s->fn)(host.gpr(), s->arg);
	if (preempt && done == CALL_DONE && !tasks.empty())
		return after_call();
	return done;
}

static inline PkCall fail(uint32_t *g, int err)
{
	g[3] = (uint32_t)err;
	return CALL_DONE;
}

static inline PkCall ok(uint32_t *g)
{
	g[3] = 0;
	return CALL_DONE;
}

PkCall PkMp::mp_nothing(uint32_t *g, int)
{
	return ok(g);
}

PkCall PkMp::mp_processors(uint32_t *g, int)
{
	g[3] = 1;
	return CALL_DONE;
}


/*
 *  Processes
 */

PkCall PkMp::mp_create_process(uint32_t *g, int)
{
	g[5] = make_id(ID_PROCESS);
	return ok(g);
}

// MPTerminateProcess: marks it; its tasks stay
PkCall PkMp::mp_terminate_process(uint32_t *g, int)
{
	PkObj *p = lookup(g[3], ID_PROCESS);
	if (!p)
		return fail(g, kMPInvalidIDErr);
	if (p->process.flags & PK_PROCESS_TERMINATED)
		return fail(g, kMPInsufficientResourcesErr);
	p->process.flags |= PK_PROCESS_TERMINATED;
	return ok(g);
}

// MPDeleteProcess: only terminated, with no tasks left
PkCall PkMp::mp_delete_process(uint32_t *g, int)
{
	PkObj *p = lookup(g[3], ID_PROCESS);
	if (!p)
		return fail(g, kMPInvalidIDErr);
	bool has_tasks = false;
	for (std::map<uint32_t, PkObj>::const_iterator it = objs.begin(); it != objs.end(); ++it)
		if (it->second.cls == ID_TASK && it->second.task.process == g[3])
			has_tasks = true;
	if (!(p->process.flags & PK_PROCESS_TERMINATED) || has_tasks)
		return fail(g, kMPInsufficientResourcesErr);
	objs.erase(g[3]);
	return ok(g);
}

// MPSetBlueProcessID(process r3)
PkCall PkMp::mp_set_blue_process(uint32_t *g, int)
{
	if (cur != PK_BLUE)
		return fail(g, kMPInsufficientResourcesErr);
	if (!lookup(g[3], ID_PROCESS))
		return fail(g, kMPInvalidIDErr);
	blue_pid = g[3];
	return ok(g);
}


/*
 *  Tasks
 */

// MPCreateTask(process r3, end queue r4, lr r6, r12 r7, entry r8, toc r9) -> r10
PkCall PkMp::mp_create_task(uint32_t *g, int)
{
	if (!lookup(g[3], ID_PROCESS))
		return fail(g, kMPInvalidIDErr);
	const uint32_t id = make_id(ID_TASK);
	make_id(ID_SEMAPHORE);		// its page-fault semaphore, as the NanoKernel numbers them
	objs[id].task.process = g[3];
	PkTask t = PkTask();
	t.id = id;
	t.state = T_CREATED;
	t.weight = PK_WEIGHT_DEFAULT;
	t.term_q = g[4];
	t.lr0 = g[6];
	t.r12 = g[7];
	t.entry = g[8];
	t.toc = g[9];
	tasks[id] = t;
	host.log("task %08x created: entry %08x toc %08x\n", id, t.entry, t.toc);
	g[10] = id;
	return ok(g);
}

// Start a task (r5 its parameter, r8 its stack)
PkCall PkMp::mp_start_task(uint32_t *g, int)
{
	std::map<uint32_t, PkTask>::iterator it = tasks.find(g[3]);
	if (it == tasks.end())
		return fail(g, kMPInvalidIDErr);
	PkTask &t = it->second;
	if (t.state != T_CREATED)
		return fail(g, kMPInsufficientResourcesErr);
	host.save_regs(t.regs, t.entry);
	memset(t.regs.gpr, 0, sizeof(t.regs.gpr));
	t.regs.gpr[1] = g[8];
	t.regs.gpr[2] = t.toc;
	t.regs.gpr[3] = g[5];
	t.regs.gpr[12] = t.r12;
	t.regs.lr = t.lr0;
	t.regs.cr = 0;
	t.state = T_READY;
	t.turn = turn_next++;
	host.log("task %08x started: pc %08x r1 %08x r3 %08x\n", g[3], t.entry, g[8], g[5]);
	return ok(g);
}

// MPTerminateTask(task, status r4): its end is posted to its queue
PkCall PkMp::mp_terminate_task(uint32_t *g, int)
{
	std::map<uint32_t, PkTask>::iterator it = tasks.find(g[3]);
	if (it == tasks.end())
		return fail(g, kMPInvalidIDErr);
	const bool self = g[3] == cur;
	const uint32_t tq = it->second.term_q;
	const PkMsg note = {{it->second.lr0, 0, 0}};
	waits.remove(g[3]);		// if it waited, it waits no more
	tasks.erase(it);
	objs.erase(g[3]);
	if (PkObj *q = lookup(tq, ID_QUEUE))
		queue_notify(tq, q, note);
	host.log("task %08x ended\n", g[3]);
	g[3] = 0;
	if (!self)
		return CALL_DONE;
	cur = 0;
	schedule();
	return CALL_SWITCHED;
}

// Is task r3 (0: the current one) the blue task -> r3
PkCall PkMp::mp_is_blue(uint32_t *g, int)
{
	g[3] = (g[3] ? g[3] : cur) == PK_BLUE;
	return CALL_DONE;
}

// MPCurrentTaskID -> r3, label r4
PkCall PkMp::mp_current_task(uint32_t *g, int)
{
	g[3] = cur;
	g[4] = current_label();
	return CALL_DONE;
}

// MPYieldWithHint: to a task that is ready, if there is one
PkCall PkMp::mp_yield(uint32_t *g, int)
{
	g[3] = 0;
	if (preempt) {
		// To the end of the queue, if anyone else can run
		if (cur == PK_BLUE) {
			if (!next_ready())
				return CALL_DONE;
			stats.delays++;
			blue_out(host.pc() + 4, true);
			schedule();
			return CALL_SWITCHED;
		}
		if (!others_ready() && (blue_ready || blue_wake_reason(host.timebase()) < 0))
			return CALL_DONE;
		task_wait(0, 0, T_READY);
		return CALL_SWITCHED;
	}
	bool ready = false;
	for (std::map<uint32_t, PkTask>::const_iterator it = tasks.begin(); it != tasks.end(); ++it)
		if (it->second.state == T_READY)
			ready = true;
	if (!ready)
		return CALL_DONE;
	if (cur == PK_BLUE)
		blue_sleep(host.pc() + 4, host.timebase());
	else
		task_wait(0, 0, T_READY);
	return CALL_SWITCHED;
}

// MPDelayUntil (MP tasks only) and MPDelayUntilSys (blue too), until r3:r4
PkCall PkMp::mp_delay_until(uint32_t *g, int blue_may)
{
	const uint64_t due = ((uint64_t)(g[3] & 0x7fffffff) << 32) | g[4];
	g[3] = 0;
	if (cur != PK_BLUE) {
		task_wait(0, due ? due : 1, T_DELAYED);
		return CALL_SWITCHED;
	}
	if (!blue_may)
		return fail(g, kMPBlueBlockingErr);
	// A time that has passed, with a task ready: as a yield. Asleep until
	// "now", blue would be the first to run again.
	if (preempt && due <= host.timebase() && next_ready())
		return mp_yield(g, 0);
	// schedule() returns at once when something blue watches is there
	blue_sleep(host.pc() + 4, due ? due : 1);
	return CALL_SWITCHED;
}

// MPSetTaskWeight(task, weight r4): 1 to 10000. Blue has one too. What
// the NanoKernel answers to a weight outside the range is not documented;
// here it is brought into it.
PkCall PkMp::mp_set_task_weight(uint32_t *g, int)
{
	if (!lookup(g[3], ID_TASK))
		return fail(g, kMPInvalidIDErr);
	const uint32_t w = g[4] < 1 ? 1 : g[4] > PK_WEIGHT_MAX ? PK_WEIGHT_MAX : g[4];
	if (g[3] == PK_BLUE)
		blue_weight = w;
	else {
		std::map<uint32_t, PkTask>::iterator it = tasks.find(g[3]);
		if (it != tasks.end())
			it->second.weight = w;
	}
	return ok(g);
}

// A task's label (r4)
PkCall PkMp::mp_set_task_label(uint32_t *g, int)
{
	PkObj *t = lookup(g[3], ID_TASK);
	if (!t)
		return fail(g, kMPInvalidIDErr);
	t->task.label = g[4];
	return ok(g);
}

PkCall PkMp::mp_set_task_type(uint32_t *g, int)
{
	if (!lookup(g[3], ID_TASK))
		return fail(g, kMPInvalidIDErr);
	return ok(g);
}


/*
 *  Queues, semaphores, critical regions and event groups
 */

// A new queue, critical region, timer, event group or notification -> r4
PkCall PkMp::mp_create(uint32_t *g, int cls)
{
	g[4] = make_id(cls);
	return ok(g);
}

// MPDeleteQueue, -Semaphore, -CriticalRegion, -Event, -Notification
PkCall PkMp::mp_delete_waitable(uint32_t *g, int cls)
{
	if (!lookup(g[3], cls))
		return fail(g, kMPInvalidIDErr);
	// Every waiter gets kMPDeletedErr, the longest waiting first.
	// Blue, if it watches the object, is woken by its absence.
	const std::vector<uint32_t> gone = waits.drop_object(g[3]);
	for (size_t i = 0; i < gone.size(); i++)
		make_ready_id(gone[i], (uint32_t)kMPDeletedErr);
	objs.erase(g[3]);
	return ok(g);
}

// MPNotifyQueue(q, r4-r6)
PkCall PkMp::mp_notify_queue(uint32_t *g, int)
{
	PkObj *q = lookup(g[3], ID_QUEUE);
	if (!q)
		return fail(g, kMPInvalidIDErr);
	const PkMsg m = {{g[4], g[5], g[6]}};
	queue_notify(g[3], q, m);
	return ok(g);
}

// MPWaitOnQueue(q, timeout r7) -> r4-r6
PkCall PkMp::mp_wait_on_queue(uint32_t *g, int)
{
	PkObj *q = lookup(g[3], ID_QUEUE);
	if (!q)
		return fail(g, kMPInvalidIDErr);
	if (!q->msgs.empty()) {
		const PkMsg m = q->msgs.front();
		q->msgs.pop_front();
		g[4] = m.w[0];
		g[5] = m.w[1];
		g[6] = m.w[2];
		return ok(g);
	}
	return wait_or_refuse(g[3], g[7]);
}

PkCall PkMp::mp_set_queue_reserve(uint32_t *g, int)
{
	if ((int32_t)g[4] < 0)
		return fail(g, kMPInsufficientResourcesErr);
	PkObj *q = lookup(g[3], ID_QUEUE);
	if (!q)
		return fail(g, kMPInvalidIDErr);
	q->queue.reserve = g[4];
	return ok(g);
}

// MPCreateSemaphore(maximum r3, initial r4) -> r5
PkCall PkMp::mp_create_semaphore(uint32_t *g, int)
{
	if ((int32_t)g[4] > (int32_t)g[3])
		return fail(g, kMPInsufficientResourcesErr);
	const uint32_t id = make_id(ID_SEMAPHORE);
	objs[id].sem.maximum = g[3];
	objs[id].sem.value = g[4];
	g[5] = id;
	return ok(g);
}

PkCall PkMp::mp_signal_semaphore(uint32_t *g, int)
{
	PkObj *s = lookup(g[3], ID_SEMAPHORE);
	if (!s)
		return fail(g, kMPInvalidIDErr);
	sem_signal(g[3], s);
	return ok(g);
}

// MPWaitOnSemaphore(id, timeout r4)
PkCall PkMp::mp_wait_on_semaphore(uint32_t *g, int)
{
	PkObj *s = lookup(g[3], ID_SEMAPHORE);
	if (!s)
		return fail(g, kMPInvalidIDErr);
	if (s->sem.value > 0) {
		s->sem.value--;
		return ok(g);
	}
	return wait_or_refuse(g[3], g[4]);
}

// MPEnterCriticalRegion(id, timeout r4, key r5): the same owner and key nest
PkCall PkMp::mp_enter_critical_region(uint32_t *g, int)
{
	PkObj *c = lookup(g[3], ID_CRITICAL);
	if (!c)
		return fail(g, kMPInvalidIDErr);
	if (c->crit.depth && (c->crit.owner != cur || c->crit.key != g[5]))
		return wait_or_refuse(g[3], g[4]);
	c->crit.depth++;
	c->crit.owner = cur;
	c->crit.key = g[5];
	return ok(g);
}

// MPExitCriticalRegion(id, key r4): the longest-waiting task gets it next.
//
// Who may exit. The MP API: "If the task does not own the critical region
// ..., MPExitCriticalRegion returns kMPInsufficientResourcesErr". Here the
// owner is known by the key: the guest's MP library keeps a word for each
// task and passes it to both calls (r5 on entry, r4 on exit; blue's is 1
// on 9.2.2), and hands the kernel's result to its caller as it is, doing
// nothing else with an error. So an exit with another key, or of a region
// nobody is in, is refused and leaves the region as it was; the task
// itself is not compared. Seen on 9.2.2 (2026-12-22: a boot, the Finder
// idle, QuickTime Player opened): 681 entries and as many exits of 6
// regions, all by blue with key 1, none nested, none refused. With no case
// of a refusal, nor of two tasks with one key, the check stays as it is; a
// refusal goes to PK_LOG whenever it happens, so that one shows.
PkCall PkMp::mp_exit_critical_region(uint32_t *g, int)
{
	PkObj *c = lookup(g[3], ID_CRITICAL);
	if (!c)
		return fail(g, kMPInvalidIDErr);
	if (!c->crit.depth || c->crit.key != g[4]) {
		host.log("mp 28: exit of critical region %08x refused: task %08x key %08x; in it: task %08x key %08x, depth %u\n",
			g[3], cur, g[4], c->crit.depth ? c->crit.owner : 0, c->crit.depth ? c->crit.key : 0, (unsigned)c->crit.depth);
		return fail(g, kMPInsufficientResourcesErr);
	}
	if (--c->crit.depth == 0) {
		if (PkTask *t = first_waiter(g[3])) {
			c->crit.depth = 1;
			c->crit.owner = t->id;
			c->crit.key = t->regs.gpr[5];
			make_ready(t, 0);
		}
	}
	return ok(g);
}

// MPSetEvent(id, flags r4)
PkCall PkMp::mp_set_event(uint32_t *g, int)
{
	PkObj *e = lookup(g[3], ID_EVENT);
	if (!e)
		return fail(g, kMPInvalidIDErr);
	set_event(g[3], e, g[4]);
	return ok(g);
}

// MPWaitForEvent(id, timeout r5) -> r4 flags
PkCall PkMp::mp_wait_for_event(uint32_t *g, int)
{
	PkObj *e = lookup(g[3], ID_EVENT);
	if (!e)
		return fail(g, kMPInvalidIDErr);
	if (e->event.flags) {
		g[4] = e->event.flags;
		e->event.flags = 0;
		if (e->event.swi & PK_EVENT_SWI)
			retire_swi(g[3], e);
		return ok(g);
	}
	return wait_or_refuse(g[3], g[5]);
}

// MPSetSWIEvent(id, level r4)
PkCall PkMp::mp_set_swi_event(uint32_t *g, int)
{
	PkObj *e = lookup(g[3], ID_EVENT);
	if (!e)
		return fail(g, kMPInvalidIDErr);
	// Levels are the 68k's interrupt priorities, 1 to 7: 0 was always 1,
	// and 8 (never reached by the scan of cells 0 to 7) is now 7
	e->event.swi = PK_EVENT_SWI | (g[4] == 0 ? 1 : g[4] > 7 ? 7 : g[4]);
	return ok(g);
}


/*
 *  Timers and notifications
 */

// MPSetTimerNotify(timer, queue/semaphore/event r4, r5-r7) and
// MPModifyNotification(notification, the same): one target of each kind
// at most
PkCall PkMp::mp_set_notify_target(uint32_t *g, int cls)
{
	PkObj *o = lookup(g[3], cls);
	if (!o)
		return fail(g, kMPInvalidIDErr);
	PkNotify &n = o->notify;
	if (lookup(g[4], ID_QUEUE)) {
		n.queue = g[4];
		n.msg[0] = g[5];
		n.msg[1] = g[6];
		n.msg[2] = g[7];
	} else if (lookup(g[4], ID_SEMAPHORE))
		n.sem = g[4];
	else if (lookup(g[4], ID_EVENT)) {
		n.event = g[4];
		n.flags = g[5];
	} else
		return fail(g, kMPInvalidIDErr);
	return ok(g);
}

// MPArmTimer(timer, time r4:r5, options r6)
// options: 1 keep the timer, 2 time is a delta, 4 time is a Duration
PkCall PkMp::mp_arm_timer(uint32_t *g, int)
{
	PkObj *t = lookup(g[3], ID_TIMER);
	if (!t)
		return fail(g, kMPInvalidIDErr);
	t->keep = (g[6] & 1) != 0;
	if ((g[6] & 4) && g[4] == PK_DURATION_FOREVER) {	// never due
		t->armed = 0;
		t->due = 0;
		return ok(g);
	}
	uint64_t when = ((uint64_t)g[4] << 32) | g[5];
	if (g[6] & 4)
		when = duration_due(g[4]) - host.timebase();
	if (g[6] & 2)
		when += t->armed;
	else if (g[6] & 4)
		when += host.timebase();
	t->armed = when;
	t->due = when ? when : 1;
	return ok(g);
}

// MPCancelTimer -> r4:r5 left
PkCall PkMp::mp_cancel_timer(uint32_t *g, int)
{
	PkObj *t = lookup(g[3], ID_TIMER);
	if (!t)
		return fail(g, kMPInvalidIDErr);
	const uint64_t now = host.timebase();
	const uint64_t left = (t->due && t->due > now) ? t->due - now : 0;
	t->due = 0;
	g[4] = (uint32_t)(left >> 32);
	g[5] = (uint32_t)left;
	return ok(g);
}

// MPDeleteTimer: only a timer
PkCall PkMp::mp_delete_timer(uint32_t *g, int)
{
	if (!lookup(g[3], ID_TIMER))
		return fail(g, kMPInvalidIDErr);
	objs.erase(g[3]);
	return ok(g);
}

// MPCauseNotification(notify r3): fires what it holds; it stays
PkCall PkMp::mp_cause_notification(uint32_t *g, int)
{
	PkObj *n = lookup(g[3], ID_NOTIFY);
	if (!n)
		return fail(g, kMPInvalidIDErr);
	const PkNotify targets = n->notify;
	fire(targets);
	return ok(g);
}

// Notification parameters (kind r4: 4 or 9)
PkCall PkMp::mp_notification_params(uint32_t *g, int)
{
	if (!lookup(g[3], ID_NOTIFY))
		return fail(g, kMPInvalidIDErr);
	g[3] = (g[4] == 4 || g[4] == 9) ? 0 : (uint32_t)kParamErrMP;
	return CALL_DONE;
}


/*
 *  IDs
 */

// MPGetNextID(class r3, previous r4) -> r4
PkCall PkMp::mp_get_next_id(uint32_t *g, int)
{
	std::map<uint32_t, PkObj>::iterator it = g[4] ? objs.upper_bound(g[4]) : objs.begin();
	while (it != objs.end() && it->second.cls != (int)g[3])
		++it;
	if (it == objs.end()) {
		g[4] = 0;
		return fail(g, kMPInvalidIDErr);
	}
	g[4] = it->first;
	return ok(g);
}

// Next ID of class r4 owned by process r3, after r5 -> r5
PkCall PkMp::mp_get_next_owned_id(uint32_t *g, int)
{
	if (!lookup(g[3], ID_PROCESS))
		return fail(g, kMPInvalidIDErr);
	std::map<uint32_t, PkObj>::iterator it = g[5] ? objs.upper_bound(g[5]) : objs.begin();
	for (; it != objs.end(); ++it) {
		if (it->second.cls != (int)g[4])
			continue;
		const uint32_t pid = it->second.cls != ID_TASK ? it->second.owner
			: it->first == PK_BLUE ? blue_pid : it->second.task.process;
		if (pid == g[3])
			break;
	}
	if (it == objs.end()) {
		g[5] = 0;
		return fail(g, kMPInvalidIDErr);
	}
	g[5] = it->first;
	return ok(g);
}

// MPGetNextCpuID(previous r4) -> r4: one CPU
PkCall PkMp::mp_get_next_cpu_id(uint32_t *g, int)
{
	if (g[4] != 0)
		return fail(g, kMPInvalidIDErr);
	g[4] = PK_CPU;
	return ok(g);
}

// MPCpuPlugin: there is none
PkCall PkMp::mp_cpu_plugin(uint32_t *g, int)
{
	g[4] = 0;
	return fail(g, kMPNoCpuPluginErr);
}


/*
 *  Areas and pages: one flat address space, nothing to map
 */

// MPCreateArea(space, PTE config r4, length r5, flags r7, base r8) -> r9
PkCall PkMp::mp_create_area(uint32_t *g, int)
{
	if (g[3] != 0 && !lookup(g[3], ID_ADDRSPACE))
		return fail(g, kMPInvalidIDErr);
	const uint32_t id = make_id(ID_AREA);
	objs[id].area.base = g[8];
	objs[id].area.length = g[5];
	objs[id].area.pte = g[4];
	g[9] = id;
	return ok(g);
}

// MPSetAreaBackingProvider(area, provider r4)
PkCall PkMp::mp_set_area_backing(uint32_t *g, int)
{
	PkObj *a = lookup(g[3], ID_AREA);
	if (!a)
		return fail(g, kMPInvalidIDErr);
	a->area.provider = g[4];
	return ok(g);
}

// Area information: 16 bytes from offset r5 -> r6-r9, count r10
PkCall PkMp::mp_area_info(uint32_t *g, int)
{
	PkObj *a = lookup(g[3], ID_AREA);
	if (!a)
		return fail(g, kMPInvalidIDErr);
	const bool ram = g[3] == PK_RAM_AREA;
	const uint32_t len = ram ? host.ram_size() : a->area.length;
	const uint32_t rec[15] = {1, 1, 0x00030001, 0, a->area.provider, ram ? 7u : a->area.pte, ram ? 0x600cu : 0xe00cu,
		ram ? host.ram_base() : a->area.base, len, 0, 0, len, 0x1000, 0, 0};
	const uint32_t off = g[5];
	if (off >= sizeof(rec) || (off & 3)) {
		g[10] = 0;
		return ok(g);
	}
	const uint32_t n = sizeof(rec) - off < 16 ? sizeof(rec) - off : 16;
	for (uint32_t k = 0; k < n / 4; k++)
		g[6 + k] = rec[off / 4 + k];
	g[10] = n;
	return ok(g);
}

// MPGetAreaFromAddress -> r5: all of RAM is one area
PkCall PkMp::mp_area_from_address(uint32_t *g, int)
{
	g[5] = PK_RAM_AREA;
	return ok(g);
}

// MPMapPage(area, logical r4, physical r5): logical = physical here; MPUnmapPages
PkCall PkMp::mp_map_pages(uint32_t *g, int map)
{
	if (!lookup(g[3], ID_AREA))
		return fail(g, kMPInvalidIDErr);
	if (map && g[4] != g[5])
		return CALL_UNKNOWN;
	return ok(g);
}

// MPGetPageAge -> r5
PkCall PkMp::mp_get_page_age(uint32_t *g, int)
{
	g[5] = 0x7fff;
	return ok(g);
}

// MPFindVictimPage -> r4 area, r5 page: no VM, walk RAM, from its first page
// (r6 0) or from the one after r7 (r6 1)
PkCall PkMp::mp_find_victim_page(uint32_t *g, int)
{
	const uint32_t base = host.ram_base();
	g[4] = PK_RAM_AREA;
	g[5] = base + ((g[6] == 1) ? ((g[7] - base + 0x1000) % host.ram_size()) : 0);
	g[9] = 1;
	g[10] = 0;
	return ok(g);
}
