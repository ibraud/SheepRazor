/*
 *  pk_wait.h - who waits on what in the NewWorld pseudo-kernel, and the
 *              emulation thread's sleep while nothing can run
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
 *  Three small parts, kept free of the emulator's headers so that
 *  tests/newworld can build and run them alone:
 *
 *  - PkWaitTable: for every object, the MP tasks that wait on it, the
 *    longest waiting first, each with the time its wait ends;
 *  - PkBlueWatch: the objects blue found unavailable since it last slept;
 *  - PkSleeper: the emulation thread's sleep, ended by another thread;
 *  - PkAlarm: a call on a thread of its own at a time the emulation thread
 *    sets (the end of a slice while MP tasks share the CPU).
 *
 *  PkWaitTable and PkBlueWatch belong to the emulation thread alone and
 *  take no lock. PkSleeper and PkAlarm are the parts other threads touch.
 */

#ifndef PK_WAIT_H
#define PK_WAIT_H

#include <stdint.h>
#include <stddef.h>
#include <map>
#include <deque>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif

// One task's wait: the time base value at which it ends, 0 for never
struct PkWaiter {
	uint32_t task;
	uint64_t due;
};

/*
 *  The waiters of every object. A task waits on one object at most. Order:
 *  the first to wait is the first woken, as Multiprocessing Services says
 *  for semaphores ("the oldest (first queued) task is unblocked"), queues
 *  and event groups ("the first waiting task is unblocked"). It names no
 *  order for critical regions; they get the same one here.
 *
 *  A waiter leaves the table through remove() whatever wakes it (a post, its
 *  timeout, the object's deletion, the task's end), so the table never names
 *  a task that does not wait.
 */
class PkWaitTable {
public:
	// The task starts to wait on obj. A wait it already had is dropped.
	void add(uint32_t obj, uint32_t task, uint64_t due)
	{
		remove(task);
		const PkWaiter w = {task, due};
		by_obj[obj].push_back(w);
		by_task[task] = obj;
	}

	// The longest-waiting task of obj, 0 for none
	uint32_t first(uint32_t obj) const
	{
		std::map<uint32_t, std::deque<PkWaiter> >::const_iterator it = by_obj.find(obj);
		return (it == by_obj.end() || it->second.empty()) ? 0 : it->second.front().task;
	}

	// The object the task waits on, 0 for none
	uint32_t object_of(uint32_t task) const
	{
		std::map<uint32_t, uint32_t>::const_iterator it = by_task.find(task);
		return it == by_task.end() ? 0 : it->second;
	}

	// The task waits no more, for whatever reason. False if it did not wait.
	bool remove(uint32_t task)
	{
		std::map<uint32_t, uint32_t>::iterator bt = by_task.find(task);
		if (bt == by_task.end())
			return false;
		std::map<uint32_t, std::deque<PkWaiter> >::iterator bo = by_obj.find(bt->second);
		if (bo != by_obj.end()) {
			std::deque<PkWaiter> &q = bo->second;
			for (std::deque<PkWaiter>::iterator w = q.begin(); w != q.end(); ++w)
				if (w->task == task) {
					q.erase(w);
					break;
				}
			if (q.empty())
				by_obj.erase(bo);
		}
		by_task.erase(bt);
		return true;
	}

	// The object goes away: its waiters, the longest waiting first, all removed
	std::vector<uint32_t> drop_object(uint32_t obj)
	{
		std::vector<uint32_t> out;
		std::map<uint32_t, std::deque<PkWaiter> >::iterator bo = by_obj.find(obj);
		if (bo == by_obj.end())
			return out;
		for (std::deque<PkWaiter>::const_iterator w = bo->second.begin(); w != bo->second.end(); ++w) {
			out.push_back(w->task);
			by_task.erase(w->task);
		}
		by_obj.erase(bo);
		return out;
	}

	// The tasks whose wait has ended by now, all removed. For one object
	// they come in waiting order.
	std::vector<uint32_t> expire(uint64_t now)
	{
		std::vector<uint32_t> out;
		for (std::map<uint32_t, std::deque<PkWaiter> >::const_iterator bo = by_obj.begin(); bo != by_obj.end(); ++bo)
			for (std::deque<PkWaiter>::const_iterator w = bo->second.begin(); w != bo->second.end(); ++w)
				if (w->due != 0 && now >= w->due)
					out.push_back(w->task);
		for (size_t i = 0; i < out.size(); i++)
			remove(out[i]);
		return out;
	}

	// The earliest end of a wait, 0 when no wait ends
	uint64_t next_due(void) const
	{
		uint64_t due = 0;
		for (std::map<uint32_t, std::deque<PkWaiter> >::const_iterator bo = by_obj.begin(); bo != by_obj.end(); ++bo)
			for (std::deque<PkWaiter>::const_iterator w = bo->second.begin(); w != bo->second.end(); ++w)
				if (w->due != 0 && (due == 0 || w->due < due))
					due = w->due;
		return due;
	}

	size_t count(uint32_t obj) const
	{
		std::map<uint32_t, std::deque<PkWaiter> >::const_iterator it = by_obj.find(obj);
		return it == by_obj.end() ? 0 : it->second.size();
	}

	size_t size(void) const { return by_task.size(); }

	void clear(void)
	{
		by_obj.clear();
		by_task.clear();
	}

	// The objects that have waiters
	std::vector<uint32_t> objects(void) const
	{
		std::vector<uint32_t> out;
		for (std::map<uint32_t, std::deque<PkWaiter> >::const_iterator bo = by_obj.begin(); bo != by_obj.end(); ++bo)
			out.push_back(bo->first);
		return out;
	}

	// The two indexes agree: every waiter is in one list, once, and no
	// list is empty. For the tests and PK_STATS.
	bool consistent(void) const
	{
		size_t n = 0;
		for (std::map<uint32_t, std::deque<PkWaiter> >::const_iterator bo = by_obj.begin(); bo != by_obj.end(); ++bo) {
			if (bo->second.empty())
				return false;
			for (std::deque<PkWaiter>::const_iterator w = bo->second.begin(); w != bo->second.end(); ++w) {
				std::map<uint32_t, uint32_t>::const_iterator bt = by_task.find(w->task);
				if (bt == by_task.end() || bt->second != bo->first)
					return false;
				n++;
			}
		}
		return n == by_task.size();
	}

private:
	std::map<uint32_t, std::deque<PkWaiter> > by_obj;
	std::map<uint32_t, uint32_t> by_task;
};


/*
 *  The objects blue asked for and did not get since it last slept. Blue is
 *  never given an object while it sleeps: it is woken, asks again and gets
 *  its answer then. So it is not in the wait table; it only watches. When
 *  the set is full the oldest entry goes, and a loop over more objects than
 *  the set holds is answered at once every time, as it would be without
 *  the set.
 */
class PkBlueWatch {
public:
	enum { CAPACITY = 8 };

	PkBlueWatch() : n(0) {}

	// Watch the object. True if it was watched already.
	bool add(uint32_t obj)
	{
		if (has(obj))
			return true;
		if (n == CAPACITY) {
			for (int i = 1; i < n; i++)
				ids[i - 1] = ids[i];
			n--;
		}
		ids[n++] = obj;
		return false;
	}

	bool has(uint32_t obj) const
	{
		for (int i = 0; i < n; i++)
			if (ids[i] == obj)
				return true;
		return false;
	}

	void clear(void) { n = 0; }
	int count(void) const { return n; }
	uint32_t at(int i) const { return ids[i]; }

private:
	uint32_t ids[CAPACITY];
	int n;
};


/*
 *  The emulation thread's sleep. kick() from any thread ends it, also when
 *  it comes before the sleep starts: the kick is kept until a sleep takes
 *  it. The flag is written and read under the mutex and the wait gives the
 *  mutex up atomically, so no kick can fall between the test and the wait.
 *  A kick that came while the thread ran ends its next sleep at once; that
 *  costs one early return and loses nothing.
 */
class PkSleeper {
public:
	PkSleeper() : pending(false) {}

	void kick(void)
	{
#if PK_WAIT_MUTANT == 1
		pending = true;			// the test's mutant: no lock around the flag
#else
		{
			std::lock_guard<std::mutex> g(lock);
			pending = true;
		}
#endif
		cond.notify_one();
	}

	// Sleep until a kick, or for usec microseconds unless forever.
	// True if a kick ended it (or was already waiting).
	bool sleep(bool forever, uint64_t usec)
	{
		std::unique_lock<std::mutex> g(lock);
#if PK_WAIT_MUTANT == 1
		// the test's mutant: the flag is tested without the lock, and the
		// wait does not test it again
		g.unlock();
		const bool was = pending;
		mutant_gap();
		g.lock();
		if (!was) {
			if (forever)
				cond.wait(g);
			else
				cond.wait_for(g, std::chrono::microseconds(usec));
		}
#else
		if (forever)
			cond.wait(g, PendingTest(this));
		else
			cond.wait_for(g, std::chrono::microseconds(usec), PendingTest(this));
#endif
		const bool kicked = pending;
		pending = false;
		return kicked;
	}

#if PK_WAIT_MUTANT == 1
	void (*mutant_gap_fn)(void) = 0;
	void mutant_gap(void) { if (mutant_gap_fn) mutant_gap_fn(); }
#endif

private:
	struct PendingTest {
		const PkSleeper *s;
		explicit PendingTest(const PkSleeper *s_) : s(s_) {}
		bool operator()() const { return s->pending; }
	};

	std::mutex lock;
	std::condition_variable cond;
	bool pending;
};


/*
 *  An alarm: ring() is called once, on the alarm's own thread, when the
 *  time set has come. set() replaces the time, clear() takes it back; both
 *  are for one thread (the emulation thread). A ring that has started
 *  when the time is replaced or taken back still comes: its receiver must
 *  not mind one too many. The thread starts at the first set() and sleeps
 *  on its condition variable while nothing is set, so an alarm that is
 *  never set costs nothing.
 */
class PkAlarm {
public:
	typedef void (*Ring)(void);

	explicit PkAlarm(Ring ring_) : ring(ring_), armed(false), quit(false), started(false), rung(0)
	{
#ifdef _WIN32
		wake = CreateEventW(NULL, FALSE, FALSE, NULL);
		// Windows 10 1803 and later; NULL before that
		timer = wake ? CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS) : NULL;
#endif
	}

	~PkAlarm()
	{
		{
			std::lock_guard<std::mutex> g(lock);
			quit = true;
		}
		cond.notify_one();
#ifdef _WIN32
		if (wake)
			SetEvent(wake);
#endif
		if (started)
			th.join();
#ifdef _WIN32
		if (timer)
			CloseHandle(timer);
		if (wake)
			CloseHandle(wake);
#endif
	}

	// Ring in usec microseconds from now
	void set(uint64_t usec)
	{
		{
			std::lock_guard<std::mutex> g(lock);
			when = std::chrono::steady_clock::now() + std::chrono::microseconds(usec);
			armed = true;
			if (!started) {
				started = true;
				th = std::thread(&PkAlarm::run, this);
			}
		}
		cond.notify_one();
#ifdef _WIN32
		if (wake)
			SetEvent(wake);
#endif
	}

	void clear(void)
	{
		std::lock_guard<std::mutex> g(lock);
		armed = false;
	}

	// How often it rang
	unsigned long rings(void)
	{
		std::lock_guard<std::mutex> g(lock);
		return rung;
	}

private:
	void run(void)
	{
#ifdef __APPLE__
		// Timers of a thread of the default class come up to 5 ms late
		// (measured on a 10 ms wait); this class's, about a tenth of the
		// wait late
		pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
		std::unique_lock<std::mutex> g(lock);
		while (!quit) {
			if (!armed) {
				cond.wait(g);
				continue;
			}
			const std::chrono::steady_clock::time_point w = when;
			const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
			if (now < w) {
#ifdef __APPLE__
				// A wait there ends late by a part of its length (1 to 2 ms
				// on 10 ms, 60 us on 250 us): wait most of the time left,
				// then again, down to a short last wait
				const std::chrono::steady_clock::duration left = w - now;
				if (left > std::chrono::microseconds(400)) {
					cond.wait_until(g, now + left * 3 / 4);
					continue;
				}
#endif
#ifdef _WIN32
				// A condition's timed wait there ends at a tick of the
				// system timer, up to 16 ms past its time (the 250 us that
				// blue is lent for an interrupt came out as 15 ms, and a
				// main task that never yields had three quarters of the
				// CPU, not a third). So: a high-resolution timer to 1 ms
				// before the time, which set() can end, then the
				// processor is given up in turns until the time comes.
				const std::chrono::steady_clock::duration left = w - now;
				const std::chrono::steady_clock::duration last = std::chrono::milliseconds(timer ? 1 : 17);
				if (left > last) {
					if (timer) {
						LARGE_INTEGER due;
						due.QuadPart = -(LONGLONG)(std::chrono::duration_cast<std::chrono::nanoseconds>(left - last).count() / 100);
						SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
						HANDLE h[2] = { wake, timer };
						g.unlock();
						WaitForMultipleObjects(2, h, FALSE, INFINITE);
						g.lock();
					} else
						cond.wait_until(g, w - last);
					continue;
				}
				g.unlock();
				std::this_thread::yield();
				g.lock();
				continue;
#endif
				cond.wait_until(g, w);
				continue;			// the time may have been replaced or taken back
			}
			armed = false;
			rung++;
			g.unlock();
			ring();
			g.lock();
		}
	}

	Ring ring;
	std::mutex lock;
	std::condition_variable cond;
	std::thread th;
	std::chrono::steady_clock::time_point when;
	bool armed, quit, started;
	unsigned long rung;
#ifdef _WIN32
	HANDLE wake, timer;		// ends the timer's wait; the high-resolution timer, if the system has one
#endif
};

#endif
