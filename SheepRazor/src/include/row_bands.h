/*
 *  row_bands.h - Rows of a picture worked on by several threads at once
 *
 *  Part of SheepRazor.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  For work that treats every row alone (a copy into texture memory, a
 *  picture written into the frame): the rows are cut into bands, the
 *  caller and a few helper threads each take the next band until none is
 *  left, and run() returns when all are done. The result is the same as
 *  one pass over the rows; the helpers sleep between calls. The number of
 *  threads follows the host's processors (threads_for_cores); the
 *  environment variable SS_ROW_THREADS=N (1 to 8) sets it, and 1 turns
 *  the helpers off. For a small picture the caller does all the rows
 *  itself.
 */

#ifndef ROW_BANDS_H
#define ROW_BANDS_H

#include <stdlib.h>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "thread_name.h"

namespace row_bands {

// Threads for a host of 'cores' logical processors, the caller among them:
// one (no helpers) below four, two on four to seven, four on eight or more.
// The copies are bound by memory, so more than four gains little, and on
// four cores the redraw and audio threads keep one each.
inline int threads_for_cores(int cores)
{
	return cores >= 8 ? 4 : cores >= 4 ? 2 : 1;
}

// Threads to use, the caller among them: SS_ROW_THREADS=N (1 to 8; 1 is
// no helpers), else by the host's processors
inline int threads_wanted(void)
{
	static int n = 0;
	if (n == 0) {
		const char *e = getenv("SS_ROW_THREADS");
		int t = e && *e ? atoi(e) : threads_for_cores((int)std::thread::hardware_concurrency());
		if (t < 1) t = 1;
		if (t > 8) t = 8;
		n = t;
	}
	return n;
}

class Pool {
public:
	Pool() {}
	// Made with new and kept for the process's life: the helpers are detached
	// and wait on the pool for good, so it cannot be taken apart under them
	~Pool() = delete;

	// work(ctx, first_row, rows) for all of [0, rows), in bands of at least
	// min_rows, on 'threads' threads with this one. One caller at a time.
	void run(int rows, int min_rows, int threads, void (*work)(void *ctx, int first, int n), void *ctx)
	{
		if (min_rows < 1) min_rows = 1;
		int bands = threads > 1 ? rows / min_rows : 1;
		if (bands > threads * 2) bands = threads * 2;	// Two each: a helper that wakes late leaves less undone
		if (bands <= 1) {
			if (rows > 0) work(ctx, 0, rows);
			return;
		}
		std::unique_lock<std::mutex> lock(m_);
		while (started_ < threads - 1) {
			std::thread(&Pool::helper, this).detach();	// Never joined: an exit() elsewhere must not wait for them
			started_++;
		}
		work_ = work; ctx_ = ctx; rows_ = rows; bands_ = bands; next_ = 0; left_ = bands;
		wake_.notify_all();
		take(lock);
		while (left_ > 0)
			done_.wait(lock);
		work_ = NULL;
	}

private:
	// Do bands until none is left to take. Called and left with the lock held.
	void take(std::unique_lock<std::mutex> &lock)
	{
		while (work_ && next_ < bands_) {
			const int k = next_++;
			const int first = (int)((long long)rows_ * k / bands_), end = (int)((long long)rows_ * (k + 1) / bands_);
			void (*work)(void *, int, int) = work_;
			void *ctx = ctx_;
			lock.unlock();
			work(ctx, first, end - first);
			lock.lock();
			if (--left_ == 0)
				done_.notify_all();
		}
	}

	void helper(void)
	{
		name_this_thread("Row bands");
		std::unique_lock<std::mutex> lock(m_);
		for (;;) {
			take(lock);
			wake_.wait(lock);
		}
	}

	std::mutex m_;
	std::condition_variable wake_, done_;
	void (*work_)(void *, int, int) = NULL;
	void *ctx_ = NULL;
	int rows_ = 0, bands_ = 0, next_ = 0, left_ = 0, started_ = 0;
};

}

#endif
