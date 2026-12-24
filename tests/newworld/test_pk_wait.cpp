/*
 *  test_pk_wait.cpp - tests of the pseudo-kernel's wait table, blue's watch
 *                     set and the emulation thread's sleep (pk_wait.h)
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Built and run by run.sh. With -DPK_WAIT_MUTANT=1 the sleep tests its flag
 *  outside the lock; the ping-pong test must then report a lost wake.
 */

#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <vector>
#include <algorithm>
#include "pk_wait.h"

static int failures = 0;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t rng_state = 12345;
static uint32_t rnd(uint32_t n)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return (rng_state >> 8) % n;
}

// The model: every wait in the order it began
struct ModelWait { uint32_t obj, task; uint64_t due; };
static std::vector<ModelWait> model;

static void model_remove(uint32_t task)
{
	for (size_t i = 0; i < model.size(); i++)
		if (model[i].task == task) {
			model.erase(model.begin() + i);
			return;
		}
}

static uint32_t model_first(uint32_t obj)
{
	for (size_t i = 0; i < model.size(); i++)
		if (model[i].obj == obj)
			return model[i].task;
	return 0;
}

static void compare(const PkWaitTable &t)
{
	CHECK(t.consistent());
	CHECK(t.size() == model.size());
	uint64_t due = 0;
	for (size_t i = 0; i < model.size(); i++) {
		CHECK(t.object_of(model[i].task) == model[i].obj);
		if (model[i].due && (due == 0 || model[i].due < due))
			due = model[i].due;
	}
	CHECK(t.next_due() == due);
	for (uint32_t obj = 1; obj <= 6; obj++) {
		CHECK(t.first(obj) == model_first(obj));
		size_t n = 0;
		for (size_t i = 0; i < model.size(); i++)
			n += model[i].obj == obj;
		CHECK(t.count(obj) == n);
	}
}

static void test_table_directed(void)
{
	PkWaitTable t;
	CHECK(t.first(1) == 0 && t.size() == 0 && t.next_due() == 0 && t.consistent());
	CHECK(!t.remove(7));

	// The first to wait is the first woken, whatever the task IDs
	t.add(1, 30, 0);
	t.add(1, 10, 500);
	t.add(1, 20, 0);
	CHECK(t.first(1) == 30);
	CHECK(t.remove(30) && !t.remove(30));
	CHECK(t.first(1) == 10);
	CHECK(t.next_due() == 500);

	// A wait that never ends does not expire; one with an end does, on time
	CHECK(t.expire(499).empty());
	std::vector<uint32_t> e = t.expire(500);
	CHECK(e.size() == 1 && e[0] == 10);
	CHECK(t.expire(~(uint64_t)0).empty());
	CHECK(t.first(1) == 20 && t.next_due() == 0);

	// A task that waits again leaves its first wait, and goes to the back
	t.add(1, 40, 0);
	t.add(2, 20, 0);
	CHECK(t.first(1) == 40 && t.first(2) == 20 && t.count(1) == 1);
	t.add(1, 20, 0);
	CHECK(t.first(2) == 0 && t.first(1) == 40 && t.count(1) == 2);

	// A deleted object gives up all its waiters, in order
	t.add(1, 50, 9);
	std::vector<uint32_t> d = t.drop_object(1);
	CHECK(d.size() == 3 && d[0] == 40 && d[1] == 20 && d[2] == 50);
	CHECK(t.size() == 0 && t.consistent() && t.next_due() == 0);
	CHECK(t.drop_object(1).empty());

	// Several expire at once, each object's in waiting order
	t.add(3, 3, 100);
	t.add(3, 1, 100);
	t.add(3, 2, 0);
	t.add(4, 9, 50);
	e = t.expire(100);
	CHECK(e.size() == 3);
	CHECK(std::find(e.begin(), e.end(), 3u) < std::find(e.begin(), e.end(), 1u));
	CHECK(t.size() == 1 && t.first(3) == 2 && t.consistent());
	t.clear();
	CHECK(t.size() == 0 && t.consistent());
}

static void test_table_random(void)
{
	PkWaitTable t;
	model.clear();
	uint64_t now = 1;
	for (int step = 0; step < 200000; step++) {
		const uint32_t obj = 1 + rnd(6), task = 100 + rnd(12);
		switch (rnd(8)) {
		case 0: case 1: case 2: {	// wait
			const uint64_t due = rnd(3) ? now + 1 + rnd(40) : 0;
			model_remove(task);
			const ModelWait w = {obj, task, due};
			model.push_back(w);
			t.add(obj, task, due);
			break;
		}
		case 3: case 4: {			// post: the first waiter goes
			const uint32_t first = t.first(obj);
			CHECK(first == model_first(obj));
			if (first) {
				CHECK(t.remove(first));
				model_remove(first);
			}
			break;
		}
		case 5: {					// the task ends
			const bool waited = t.object_of(task) != 0;
			CHECK(t.remove(task) == waited);
			model_remove(task);
			break;
		}
		case 6: {					// the object is deleted
			std::vector<uint32_t> d = t.drop_object(obj);
			std::vector<uint32_t> m;
			for (size_t i = 0; i < model.size(); )
				if (model[i].obj == obj) {
					m.push_back(model[i].task);
					model.erase(model.begin() + i);
				} else
					i++;
			CHECK(d == m);
			break;
		}
		case 7: {					// time passes
			now += rnd(20);
			std::vector<uint32_t> e = t.expire(now);
			std::vector<uint32_t> m;
			for (size_t i = 0; i < model.size(); )
				if (model[i].due && now >= model[i].due) {
					m.push_back(model[i].task);
					model.erase(model.begin() + i);
				} else
					i++;
			std::sort(e.begin(), e.end());
			std::sort(m.begin(), m.end());
			CHECK(e == m);
			break;
		}
		}
		compare(t);
		if (failures > 20)
			return;
	}
}

static void test_watch(void)
{
	PkBlueWatch w;
	CHECK(!w.has(5) && w.count() == 0);
	CHECK(!w.add(5));
	CHECK(w.add(5) && w.count() == 1);
	CHECK(!w.add(6) && w.has(5) && w.has(6));
	w.clear();
	CHECK(!w.has(5) && !w.has(6) && w.count() == 0);
	for (uint32_t i = 1; i <= PkBlueWatch::CAPACITY; i++)
		CHECK(!w.add(i));
	CHECK(w.count() == PkBlueWatch::CAPACITY && w.has(1));
	CHECK(!w.add(99));				// full: the oldest goes
	CHECK(w.count() == PkBlueWatch::CAPACITY && !w.has(1) && w.has(2) && w.has(99));
}

static uint64_t now_us(void)
{
	return std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

#if PK_WAIT_MUTANT == 1
static void gap(void) { std::this_thread::sleep_for(std::chrono::microseconds(200)); }
#endif

static void test_sleeper_basic(void)
{
	PkSleeper s;
	// No kick: the sleep lasts its time
	uint64_t t0 = now_us();
	CHECK(!s.sleep(false, 20000));
	CHECK(now_us() - t0 >= 19000);
	// A kick before the sleep ends it at once, and only once
	s.kick();
	s.kick();
	t0 = now_us();
	CHECK(s.sleep(false, 2000000));
	CHECK(now_us() - t0 < 500000);
	CHECK(!s.sleep(false, 1000));
	// A kick from another thread ends a sleep without a time
	std::thread k([&s] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); s.kick(); });
	t0 = now_us();
	CHECK(s.sleep(true, 0));
	CHECK(now_us() - t0 >= 20000);
	k.join();
	// A kick well before the time ends a timed sleep early
	std::thread k2([&s] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); s.kick(); });
	t0 = now_us();
	CHECK(s.sleep(false, 5000000));
	CHECK(now_us() - t0 < 2000000);
	k2.join();
}

// Ping-pong. One thread posts work and kicks; the other takes all the work
// there is and sleeps without a time. A kick lost between the look for work
// and the sleep leaves the sleeper down with work waiting: the poster sees
// no progress for 2 s and says so.
static bool test_sleeper_lost_wake(int rounds)
{
	PkSleeper s;
#if PK_WAIT_MUTANT == 1
	s.mutant_gap_fn = gap;
#endif
	std::atomic<int> posted(0), taken(0);
	std::atomic<bool> lost(false);
	std::thread sleeper([&] {
		for (;;) {
			taken.store(posted.load());
			if (taken.load() >= rounds || lost.load())
				return;
			s.sleep(true, 0);
		}
	});
	for (int i = 0; i < rounds && !lost.load(); i++) {
		if (rnd(4) == 0)
			std::this_thread::yield();
		posted.fetch_add(1);
		s.kick();
		const uint64_t t0 = now_us();
		while (taken.load() < posted.load())
			if (now_us() - t0 > 2000000) {
				lost.store(true);
				break;
			}
	}
	if (lost.load()) {
		// let the sleeper out
		for (int i = 0; i < 100; i++) {
			s.kick();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	sleeper.join();
	return !lost.load();
}

// The alarm: it rings once, when its time has come; a later set() replaces
// the time, clear() takes it back, and one that was never set has no thread
static std::atomic<int> alarm_rings(0);
static std::atomic<uint64_t> alarm_rang_at(0);
static void alarm_ring(void)
{
	alarm_rang_at.store(now_us());
	alarm_rings.fetch_add(1);
}

static void test_alarm(void)
{
	{
		PkAlarm never(alarm_ring);			// destroyed with no thread to join
	}
	PkAlarm a(alarm_ring);
	a.clear();
	uint64_t t0 = now_us();
	a.set(20000);
	std::this_thread::sleep_for(std::chrono::milliseconds(10));
	CHECK(alarm_rings.load() == 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	CHECK(alarm_rings.load() == 1 && a.rings() == 1);
	CHECK(alarm_rang_at.load() - t0 >= 20000 && alarm_rang_at.load() - t0 < 60000);
	std::this_thread::sleep_for(std::chrono::milliseconds(40));
	CHECK(alarm_rings.load() == 1);			// once

	a.set(20000);							// taken back
	a.clear();
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	CHECK(alarm_rings.load() == 1);

	a.set(500000);							// replaced by an earlier time, then by a later one
	t0 = now_us();
	a.set(10000);
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	CHECK(alarm_rings.load() == 2 && alarm_rang_at.load() - t0 >= 10000);
	a.set(10000);
	a.set(80000);
	std::this_thread::sleep_for(std::chrono::milliseconds(40));
	CHECK(alarm_rings.load() == 2);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	CHECK(alarm_rings.load() == 3);

	a.set(0);								// now
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	CHECK(alarm_rings.load() == 4);

	// How late it rings: the 250 us that blue is lent for an interrupt,
	// and a 10 ms slice (the middle of 21 of each)
	for (int k = 0; k < 2; k++) {
		const uint64_t wait = k ? 10000 : 250;
		std::vector<uint64_t> late;
		for (int i = 0; i < 21; i++) {
			const int before = alarm_rings.load();
			t0 = now_us();
			a.set(wait);
			while (alarm_rings.load() == before)
				std::this_thread::sleep_for(std::chrono::microseconds(100));
			late.push_back(alarm_rang_at.load() - t0 - wait);
			CHECK(alarm_rang_at.load() - t0 >= wait);
		}
		std::sort(late.begin(), late.end());
		printf("pk_wait: the alarm after %u us rings %u us late (middle of 21; most %u)\n", (unsigned)wait, (unsigned)late[10], (unsigned)late[20]);
		CHECK(late[10] < 3000);
	}
	const int rings_so_far = alarm_rings.load();

	// Set again and again from the emulation thread while it rings
	for (int i = 0; i < 2000; i++) {
		a.set(rnd(300));
		if (rnd(3) == 0)
			a.clear();
		if (rnd(50) == 0)
			std::this_thread::sleep_for(std::chrono::microseconds(400));
	}
	a.set(10000000);						// destroyed while set: no ring, and the thread ends
	const int n = alarm_rings.load();
	CHECK(n > rings_so_far && n <= rings_so_far + 2000);
}

int main(void)
{
#if PK_WAIT_MUTANT == 1
	// The mutant must lose a wake; exit 0 means the test caught it
	const bool ok = test_sleeper_lost_wake(20000);
	printf("mutant (flag tested outside the lock): %s\n", ok ? "NOT caught" : "caught, a wake was lost");
	return ok ? 1 : 0;
#else
	test_table_directed();
	test_table_random();
	test_watch();
	test_sleeper_basic();
	CHECK(test_sleeper_lost_wake(300000));
	test_alarm();
	printf("pk_wait: %s\n", failures ? "FAILED" : "all tests passed");
	return failures ? 1 : 0;
#endif
}
