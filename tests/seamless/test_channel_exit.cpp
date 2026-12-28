/*
 *  test_channel_exit.cpp - the test channel while the emulator shuts down
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  Commands run on the channel's own thread and read the guest's memory.
 *  After TestCtlExit() returns the emulator releases that memory, so no
 *  command may run from then on, and none may still be running: one that
 *  did ended the emulator with a memory fault at shut-down. The channel
 *  itself (seamless/testctl.cpp) is built here with a command of the
 *  test's own, which takes a while and notes whether it ran, started or
 *  ended, after TestCtlExit() had returned. A client sends lines without
 *  a pause meanwhile. POSIX hosts.
 */

#include "sysdeps.h"
#include "prefs.h"
#include "testctl.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static int port;
static volatile int gone = 0;			// "The guest's memory is released"
static volatile int ran = 0, ran_late = 0;	// Commands run; those that touched it afterwards
static volatile int refused = 0;

int32 PrefsFindInt32(const char *) { return port; }

std::string TestCtlCommand(const std::string &)
{
	if (__sync_fetch_and_add(&gone, 0))
		__sync_fetch_and_add(&ran_late, 1);
	usleep(20000);		// A command that takes a while, as "shot" does
	if (__sync_fetch_and_add(&gone, 0))
		__sync_fetch_and_add(&ran_late, 1);
	__sync_fetch_and_add(&ran, 1);
	return "ok";
}

static void *client(void *)
{
	int s = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16)port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0)
		return NULL;
	char reply[128];
	for (int n = 0; n < 200; n++) {
		if (send(s, "peek 0x16a 4\n", 13, 0) != 13)
			break;
		ssize_t got = recv(s, reply, sizeof(reply) - 1, 0);
		if (got <= 0)
			break;
		reply[got] = 0;
		if (!strncmp(reply, "err", 3))
			__sync_fetch_and_add(&refused, 1);
	}
	close(s);
	return NULL;
}

int main()
{
	int failed = 0;
	for (int round = 0; round < 10; round++) {
		port = 47000 + (getpid() % 1000) * 10 + round;
		__sync_fetch_and_and(&gone, 0);
		TestCtlInit();
		pthread_t t;
		pthread_create(&t, NULL, client, NULL);
		// Shut down at a different point of a command each round
		usleep(50000 + round * 3700);
		// The channel's thread adds to ran: read it as it is written
		const int before = __sync_fetch_and_add(&ran, 0);
		TestCtlExit();
		__sync_fetch_and_add(&gone, 1);
		usleep(100000);
		if (before == 0 && __sync_fetch_and_add(&ran, 0) == 0) {
			printf("FAILED: round %d: no command ran before the shut-down (port %d in use?)\n", round, port);
			failed++;
		}
		pthread_cancel(t);
		pthread_join(t, NULL);
	}
	if (ran_late) {
		printf("FAILED: commands ran after TestCtlExit() returned (%d times in 10 shut-downs)\n", ran_late);
		failed++;
	}
	if (!refused) {
		printf("FAILED: no line was refused after the shut-down\n");
		failed++;
	}
	printf("%d commands ran, %d lines refused after the shut-downs, %d ran late\n", ran, refused, ran_late);
	printf(failed ? "test_channel_exit FAILED\n" : "test_channel_exit passed\n");
	return failed != 0;
}
