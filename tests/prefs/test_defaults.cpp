/*
 *  test_defaults.cpp - what a VM's prefs give when they leave an item out
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  Builds BasiliskII/src/prefs.cpp with a real items table (SheepRazor's,
 *  or Basilisk II's) and the real Unix and macOS platform part
 *  (BasiliskII/src/Unix/prefs_unix.cpp, which both emulators build), and
 *  reads VM folders' prefs the way the emulator does (PrefsInit):
 *  - prefs with no extfs line share no folder: extfs is absent or empty,
 *    never the host's root, and the file saved from them names none;
 *  - an extfs line keeps its folder, saved and read again;
 *  - an extfs line with no value, as the Launcher writes for a new VM,
 *    shares none either.
 *  defaults.sh builds it and runs it in a folder of its own; exit 0 when
 *  every check passes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "sysdeps.h"
#include "prefs.h"

// The emulator's XPRAM code owns this; prefs_unix.cpp sets it on Linux
std::string xpram_name;

void prefs_init(void) {}
void prefs_exit(void) {}
// The serial ports' defaults come from the host's sys_*.cpp
void SysAddSerialPrefs(void) {}

static int failures, checks;

static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static std::string slurp(const std::string &path)
{
	std::string s;
	FILE *f = fopen(path.c_str(), "rb");
	if (!f)
		return s;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		s.append(buf, n);
	fclose(f);
	return s;
}

static void spit(const std::string &path, const std::string &s)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f) {
		fwrite(s.data(), 1, s.size(), f);
		fclose(f);
	}
}

// The value of the file's extfs line, or "(none)" when it has none
static std::string saved_extfs(const std::string &text)
{
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		if (line == "extfs" || line.compare(0, 6, "extfs ") == 0)
			return line.size() > 6 ? line.substr(6) : "";
		at = end + 1;
	}
	return "(none)";
}

// Reads VM/prefs holding body as the emulator does, then saves them
static void start(const std::string &vm, const std::string &body)
{
	mkdir(vm.c_str(), 0755);
	spit(vm + "/prefs", body);
	int argc = 1;
	char arg0[] = "SheepRazor";
	char *args[] = {arg0, NULL};
	char **argv = args;
	PrefsInit(vm.c_str(), argc, argv);
}

static bool shares_nothing(void)
{
	const char *e = PrefsFindString("extfs");
	return e == NULL || e[0] == 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: test_defaults EMPTY_FOLDER\n");
		return 2;
	}
	std::string root = argv[1];
	std::string base = "rom ROM\ndisk disk.hfv\nramsize 268435456\n";

	// No extfs line
	std::string vm = root + "/none.sheepvm";
	start(vm, base);
	check(shares_nothing(), "no extfs line: no shared folder");
	const char *e = PrefsFindString("extfs");
	check(e == NULL || strcmp(e, "/") != 0, "no extfs line: not the host's root");
	SavePrefs();
	std::string saved = saved_extfs(slurp(vm + "/prefs"));
	check(saved == "(none)" || saved.empty(), "no extfs line: the saved file names no folder");
	PrefsExit();
	start(vm, slurp(vm + "/prefs"));
	check(shares_nothing(), "no extfs line, saved and read again: no shared folder");
	PrefsExit();

	// A folder named
	vm = root + "/named.sheepvm";
	start(vm, base + "extfs " + root + "/share\n");
	e = PrefsFindString("extfs");
	check(e != NULL && root + "/share" == e, "an extfs line keeps its folder");
	SavePrefs();
	check(saved_extfs(slurp(vm + "/prefs")) == root + "/share", "an extfs line is saved");
	PrefsExit();
	start(vm, slurp(vm + "/prefs"));
	e = PrefsFindString("extfs");
	check(e != NULL && root + "/share" == e, "an extfs line, saved and read again, keeps its folder");
	PrefsExit();

	// The Launcher's new VM: an extfs line with no value
	vm = root + "/launcher.sheepvm";
	start(vm, base + "extfs \n");
	check(shares_nothing(), "an empty extfs line: no shared folder");
	PrefsExit();
	start(vm, base + "extfs\n");
	check(shares_nothing(), "an extfs keyword alone: no shared folder");
	PrefsExit();

	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
