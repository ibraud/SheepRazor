/*
 *  testctl.cpp - Scripted test control channel: the channel
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  A line-based protocol on a loopback TCP port, for driving the guest from
 *  test scripts on hosts where nobody is at the screen. One command per
 *  line, one reply line per command ("ok ..." or "err ..."). The commands
 *  are in testctl_commands.cpp, which lists them.
 */

#include "sysdeps.h"
#include "prefs.h"
#include "testctl.h"
#include "thread_name.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <pthread.h>
typedef int sock_t;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
#endif

static sock_t listen_sock = INVALID_SOCKET;

// Set by TestCtlInit() and cleared by TestCtlExit(), on the emulator's
// thread, and read by the channel's: with full barriers, as below, since
// a volatile flag shared by two threads is a data race in C++. The
// channel's thread is given the listening socket when it starts, and
// never reads listen_sock, which TestCtlExit() clears.
static volatile int running = 0;

// Commands read guest memory, the frame and the devices from the
// channel's own thread. Once the emulator starts to take those apart,
// none may run: commands_open is cleared first, and TestCtlExit() waits
// for the one in progress (commands_busy). Both are read and written
// with full barriers, so that a command either sees the channel closed
// or is seen by the wait.
static volatile int commands_open = 0;
static volatile int commands_busy = 0;

static std::string run_command(const std::string &line)
{
	__sync_fetch_and_add(&commands_busy, 1);
	std::string reply = __sync_fetch_and_add(&commands_open, 0) ? TestCtlCommand(line) : std::string("err the emulator is shutting down");
	__sync_fetch_and_sub(&commands_busy, 1);
	return reply;
}

static void serve(sock_t s)
{
	std::string buf;
	char tmp[512];
	for (;;) {
		int n = recv(s, tmp, sizeof(tmp), 0);
		if (n <= 0)
			break;
		buf.append(tmp, n);
		size_t pos;
		while ((pos = buf.find('\n')) != std::string::npos) {
			std::string line = buf.substr(0, pos);
			buf.erase(0, pos + 1);
			if (!line.empty() && line[line.size() - 1] == '\r')
				line.erase(line.size() - 1);
			if (line == "quit") {
				CLOSESOCK(s);
				return;
			}
			std::string reply = run_command(line) + "\n";
			send(s, reply.c_str(), (int)reply.size(), 0);
		}
	}
	CLOSESOCK(s);
}

#ifdef _WIN32
static DWORD WINAPI accept_loop(LPVOID arg)
#else
static void *accept_loop(void *arg)
#endif
{
	const sock_t ls = (sock_t)(uintptr_t)arg;
	name_this_thread("testctl");
	while (__sync_fetch_and_add(&running, 0)) {
		sock_t s = accept(ls, NULL, NULL);
		if (s == INVALID_SOCKET)
			break;
		serve(s);		// One client at a time is enough for test scripts
	}
	return 0;
}


/*
 *  Initialization
 */

void TestCtlInit(void)
{
	int port = PrefsFindInt32("testctl");
	if (port <= 0 || port > 65535)
		return;

#ifdef _WIN32
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return;
#endif

	listen_sock = socket(AF_INET, SOCK_STREAM, 0);
	if (listen_sock == INVALID_SOCKET)
		return;
	int one = 1;
	setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons((uint16)port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);	// Never reachable from other machines
	if (bind(listen_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listen_sock, 1) != 0) {
		fprintf(stderr, "testctl: cannot listen on 127.0.0.1:%d\n", port);
		CLOSESOCK(listen_sock);
		listen_sock = INVALID_SOCKET;
		return;
	}

	__sync_fetch_and_or(&running, 1);
	__sync_fetch_and_or(&commands_open, 1);
#ifdef _WIN32
	CreateThread(NULL, 0, accept_loop, (LPVOID)(uintptr_t)listen_sock, 0, NULL);
#else
	pthread_t t;
	pthread_create(&t, NULL, accept_loop, (void *)(uintptr_t)listen_sock);
	pthread_detach(t);
#endif
	fprintf(stderr, "testctl: listening on 127.0.0.1:%d\n", port);
}

/*
 *  Deinitialization: before the emulator takes anything apart that a
 *  command uses. A client that stays connected is told so from here on.
 */

void TestCtlExit(void)
{
	__sync_fetch_and_and(&running, 0);
	__sync_fetch_and_and(&commands_open, 0);
	// The command in progress ends on its own. Not for ever: one that
	// waits for the thread that called this would never end.
	for (int ms = 0; ms < 3000 && __sync_fetch_and_add(&commands_busy, 0) != 0; ms++) {
#ifdef _WIN32
		Sleep(1);
#else
		usleep(1000);
#endif
	}
	if (listen_sock != INVALID_SOCKET) {
		CLOSESOCK(listen_sock);
		listen_sock = INVALID_SOCKET;
	}
}
