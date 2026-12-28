/*
 *  test_script.cpp - A script of OpenGL calls against what Apple's library answered
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Makes the calls of a script (tools/gl/mkglscript.py's "text") to the
 *  state machine, with a pretend guest and the small software GPU of
 *  soft_gpu.h, and compares each call's result and error and each region
 *  of memory with a file that mkglscript.py's "read" printed in a guest:
 *  Apple's OpenGL 1.2.4 with its software renderer, on Mac OS 9.2.2.
 *
 *      test_script SCRIPT EXPECTED [KNOWN]     compare
 *      test_script SCRIPT                      print what "read" would
 *
 *  KNOWN lists the differences that stay, one a line with its reason:
 *  "c NUMBER reason" (or "c FIRST-LAST reason" for a run of calls) or
 *  "r NAME reason" (a name ending in * stands for all that start so). A difference not listed fails, and so does a
 *  listed one that is gone.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/opengl/gl_context.h"
#include "soft_gpu.h"

#include <stdarg.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 8 << 20;
uint8 *guest_memory;

static bool verbose = false;
namespace gl {
void Note(const char *fmt, ...)
{
	if (!verbose)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
void Missing(const char *what) { if (verbose) fprintf(stderr, "missing: %s\n", what); }
}

struct FunctionInfo { const char *name, *ret, *sig; };
static const FunctionInfo functions[] = {
#define GL_FUNCTION(n, name, ret, args) {#name, #ret, args},
#include "../../SheepRazor/src/opengl/gl_functions.inc"
#undef GL_FUNCTION
};

struct Call { int f; std::string name; std::vector<gl::Arg> args; std::string text; };
struct Region { std::string name; uint32 off, size; char kind; int tol; };
struct Result { uint32 ret, err; };

static const char *error_name(uint32 e)
{
	static char buf[16];
	switch (e) {
	case 0: return "ok";
	case 0x500: return "INVALID_ENUM";
	case 0x501: return "INVALID_VALUE";
	case 0x502: return "INVALID_OPERATION";
	case 0x503: return "STACK_OVERFLOW";
	case 0x504: return "STACK_UNDERFLOW";
	case 0x505: return "OUT_OF_MEMORY";
	}
	snprintf(buf, sizeof(buf), "%x", e);
	return buf;
}

static std::vector<std::string> words(const std::string &line)
{
	std::vector<std::string> w;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r' || line[i] == '\n')) i++;
		size_t j = i;
		while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' && line[j] != '\n') j++;
		if (j > i) w.push_back(line.substr(i, j - i));
		i = j;
	}
	return w;
}

static std::vector<uint8> unhex(const std::string &s)
{
	std::vector<uint8> b(s.size() / 2);
	for (size_t i = 0; i < b.size(); i++) {
		unsigned v = 0;
		sscanf(s.c_str() + 2 * i, "%2x", &v);
		b[i] = (uint8)v;
	}
	return b;
}

static bool read_line(FILE *f, std::string &line)
{
	line.clear();
	int ch;
	while ((ch = fgetc(f)) != EOF && ch != '\n')
		line.push_back((char)ch);
	return ch != EOF || !line.empty();
}

static float be_float(const uint8 *p)
{
	const uint32 u = (uint32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
	float x;
	memcpy(&x, &u, 4);
	return x;
}

static bool differs(const Region &r, const std::vector<uint8> &a, const std::vector<uint8> &b)
{
	if (r.kind == 's')
		return false;
	if (a.size() != b.size())
		return true;
	if (r.kind == 'x')
		return a != b;
	if (r.kind == 'p') {
		for (size_t i = 0; i < a.size(); i++)
			if (abs((int)a[i] - (int)b[i]) > r.tol)
				return true;
		return false;
	}
	if (a == b)
		return false;
	for (size_t i = 0; i + 4 <= a.size(); i += 4) {
		const float x = be_float(&a[i]), y = be_float(&b[i]);
		const float m = fabsf(x) > 1 ? fabsf(x) : 1;
		if (!(fabsf(x - y) <= r.tol / 1000.0f * m))
			return true;
	}
	return false;
}

static std::string hex(const std::vector<uint8> &b)
{
	std::string s;
	char t[4];
	for (size_t i = 0; i < b.size(); i++) {
		snprintf(t, sizeof(t), "%02x", b[i]);
		s += t;
	}
	return s;
}

static bool asked_alpha, asked_stencil, asked_accum;

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "-v")) {
		verbose = true;
		argv++;
		argc--;
	}
	if (argc < 2) {
		fprintf(stderr, "test_script [-v] SCRIPT [EXPECTED [KNOWN]]\n");
		return 2;
	}
	std::map<std::string, int> by_name;
	for (int i = 0; i < gl::F_COUNT; i++)
		by_name[functions[i].name] = i;

	std::vector<uint8> data;
	uint32 out_size = 0;
	std::vector<Call> calls;
	std::vector<Region> regions;
	FILE *f = fopen(argv[1], "r");
	if (!f) {
		fprintf(stderr, "no script %s\n", argv[1]);
		return 2;
	}
	const uint32 data_at = guest_base + 0x10000, out_at = guest_base + 0x100000, answer_at = guest_base + 0x8000;
	std::string line;
	while (read_line(f, line)) {
		std::vector<std::string> w = words(line);
		if (w.empty())
			continue;
		if (w[0] == "data" && w.size() > 1)
			data = unhex(w[1]);
		else if (w[0] == "attribs") {
			// aglChoosePixelFormat's list: what it asks for of alpha (11), stencil (13) and accumulation (14 to 17)
			for (size_t i = 1; i < w.size(); i++) {
				const int a = atoi(w[i].c_str());
				if (a >= 10 && a <= 17 && i + 1 < w.size()) {
					const int v = atoi(w[++i].c_str());
					if (a == 11) asked_alpha = v > 0;
					else if (a == 13) asked_stencil = v > 0;
					else if (a >= 14) asked_accum = v > 0;
				}
			}
		} else if (w[0] == "out")
			out_size = (uint32)atoi(w[1].c_str());
		else if (w[0] == "c") {
			Call c;
			c.name = w[1];
			c.text = line;
			if (!by_name.count(w[1])) {
				fprintf(stderr, "no call %s\n", w[1].c_str());
				return 2;
			}
			c.f = by_name[w[1]];
			for (size_t i = 2; i < w.size(); i++) {
				gl::Arg a;
				a.u = 0;
				a.d = 0;
				const std::string v = w[i].substr(w[i].find(':') + 1);
				if (w[i][0] == 'i' && w[i][1] == ':') a.u = (uint32)strtoul(v.c_str(), NULL, 10);
				else if (w[i][0] == 'i') a.u = data_at + (uint32)atoi(v.c_str());		// in:
				else if (w[i][0] == 'o') a.u = out_at + (uint32)atoi(v.c_str());
				else a.d = w[i][0] == 'f' ? (double)(float)atof(v.c_str()) : atof(v.c_str());
				c.args.push_back(a);
			}
			c.args.resize(16);
			calls.push_back(c);
		} else if (w[0] == "r" && w.size() >= 6) {
			Region r = {w[1], (uint32)atoi(w[2].c_str()), (uint32)atoi(w[3].c_str()), w[4][0], atoi(w[5].c_str())};
			regions.push_back(r);
		}
	}
	fclose(f);

	guest_memory = (uint8 *)calloc(RAMSize, 1);
	if (data.size() > 0xf0000 - 0x10000 || out_size > RAMSize - 0x100000) {
		fprintf(stderr, "the script is too big\n");
		return 2;
	}
	if (!data.empty())
		memcpy(Mac2HostAddr(data_at), &data[0], data.size());
	memset(Mac2HostAddr(out_at), 0xee, out_size);
	(void)answer_at;

	// The context the guest program asks for: the script's "attribs" line
	gl::Shared *shared = gl::SharedNew();
	gl::Format format;
	format.double_buffer = true;
	format.alpha = asked_alpha ? 8 : 0;
	format.depth = 32;				// Apple's gives 32 bits whatever is asked
	format.stencil = asked_stencil ? 8 : 0;
	format.accum = asked_accum ? 16 : 0;
	gl::Context *ctx = gl::ContextNew(shared, format);
	gl::ContextSetSize(ctx, 320, 240);

	std::vector<Result> results(calls.size());
	bool inside = false;
	const int get_error = by_name["glGetError"];
	for (size_t k = 0; k < calls.size(); k++) {
		const Call &c = calls[k];
		if (verbose)
			fprintf(stderr, "%d %s\n", (int)k, c.text.c_str());
		const uint32 ret = gl::ContextCall(ctx, c.f, &c.args[0]);
		results[k].ret = strcmp(functions[c.f].ret, "v") ? ret : 0;
		if (c.name == "glBegin") inside = true;
		else if (c.name == "glEnd") inside = false;
		gl::Arg none[16];
		memset(none, 0, sizeof(none));
		results[k].err = inside ? 0 : gl::ContextCall(ctx, get_error, none);
	}
	// What follows reads only the results and the guest's memory. Freed
	// here, so that LeakSanitizer reports only what the library loses
	gl::ContextDelete(ctx);
	gl::SharedDelete(shared);

	if (argc < 3) {
		for (size_t k = 0; k < calls.size(); k++)
			printf("c %d %s %x %s\n", (int)k, calls[k].name.c_str(), results[k].ret, error_name(results[k].err));
		for (size_t i = 0; i < regions.size(); i++) {
			const uint8 *p = Mac2HostAddr(out_at + regions[i].off);
			printf("r %s %s\n", regions[i].name.c_str(), hex(std::vector<uint8>(p, p + regions[i].size)).c_str());
		}
		return 0;
	}

	// What Apple's library answered
	std::map<int, std::string> want_calls;
	std::map<std::string, std::vector<uint8> > want_regions;
	f = fopen(argv[2], "r");
	if (!f) {
		fprintf(stderr, "no file %s\n", argv[2]);
		return 2;
	}
	while (read_line(f, line)) {
		std::vector<std::string> w = words(line);
		if (w.size() >= 5 && w[0] == "c")
			want_calls[atoi(w[1].c_str())] = w[3] + " " + w[4];
		else if (w.size() >= 2 && w[0] == "r")
			want_regions[w[1]] = unhex(w.size() > 2 ? w[2] : "");
	}
	fclose(f);

	// The differences that stay. "c NUMBER": a call's result. "e NAME OURS
	// APPLES": every call of that function whose error is OURS here and
	// APPLES in Apple's. "r NAME": a region. * in a name is anything.
	std::set<int> known_calls;
	std::vector<std::string> known_regions, known_errors;
	std::set<std::string> used;
	if (argc > 3 && (f = fopen(argv[3], "r"))) {
		while (read_line(f, line)) {
			std::vector<std::string> w = words(line);
			if (w.size() >= 2 && w[0] == "c") {
				// One call, or FIRST-LAST
				const int first = atoi(w[1].c_str());
				const size_t dash = w[1].find('-');
				const int last = dash == std::string::npos ? first : atoi(w[1].c_str() + dash + 1);
				for (int n = first; n <= last; n++)
					known_calls.insert(n);
			}
			else if (w.size() >= 4 && w[0] == "e")
				known_errors.push_back(w[1] + " " + w[2] + " " + w[3]);
			else if (w.size() >= 2 && w[0] == "r")
				known_regions.push_back(w[1]);
		}
		fclose(f);
	}
	struct Glob {
		static bool match(const char *p, const char *s)
		{
			for (; *p; p++, s++) {
				if (*p == '*') {
					for (;; s++) {
						if (match(p + 1, s))
							return true;
						if (!*s)
							return false;
					}
				}
				if (*p != *s)
					return false;
			}
			return !*s;
		}
	};
	auto known_region = [&](const std::string &name) -> bool {
		bool found = false;
		for (size_t i = 0; i < known_regions.size(); i++)
			if (Glob::match(known_regions[i].c_str(), name.c_str())) {
				used.insert(known_regions[i]);
				found = true;
			}
		return found;
	};
	auto known_error = [&](const std::string &name, const std::string &ours, const std::string &apples) -> bool {
		const size_t a = ours.find(' '), b = apples.find(' ');
		if (a == std::string::npos || b == std::string::npos || ours.compare(0, a, apples, 0, b) != 0)
			return false;			// Only where what is returned is the same
		const std::string key = name + " " + ours.substr(a + 1) + " " + apples.substr(b + 1);
		if (std::find(known_errors.begin(), known_errors.end(), key) == known_errors.end())
			return false;
		used.insert("e " + key);
		return true;
	};

	int bad = 0, stay = 0;
	for (size_t k = 0; k < calls.size(); k++) {
		char ours[64];
		snprintf(ours, sizeof(ours), "%x %s", results[k].ret, error_name(results[k].err));
		const bool same = want_calls[(int)k] == ours;
		const bool known = known_calls.count((int)k) != 0 || (!same && known_error(calls[k].name, ours, want_calls[(int)k]));
		if (!same && known)
			stay++;
		else if (!same) {
			bad++;
			printf("FAIL  call %d: %s\n      here %s, Apple's %s\n", (int)k, calls[k].text.c_str(), ours, want_calls[(int)k].c_str());
		} else if (known) {
			bad++;
			printf("FAIL  call %d is listed as a known difference and is none\n", (int)k);
		}
	}
	for (size_t i = 0; i < regions.size(); i++) {
		const Region &r = regions[i];
		const uint8 *p = Mac2HostAddr(out_at + r.off);
		const std::vector<uint8> ours(p, p + r.size);
		const bool same = !differs(r, ours, want_regions[r.name]);
		const bool known = !same && known_region(r.name);
		if (!same && known)
			stay++;
		else if (!same) {
			bad++;
			printf("FAIL  region %s (%c %d)\n      here    %s\n      Apple's %s\n", r.name.c_str(), r.kind, r.tol,
				hex(ours).c_str(), hex(want_regions[r.name]).c_str());
		}
	}
	for (size_t i = 0; i < known_regions.size(); i++)
		if (!used.count(known_regions[i])) {
			// A pattern stays as long as one region it names differs
			bad++;
			printf("FAIL  region %s is listed as a known difference and none is\n", known_regions[i].c_str());
		}
	for (size_t i = 0; i < known_errors.size(); i++)
		if (!used.count("e " + known_errors[i])) {
			bad++;
			printf("FAIL  error %s is listed as a known difference and none is\n", known_errors[i].c_str());
		}
	printf("script %s: %d calls, %d regions, %d known differences, %d failed\n", argv[1], (int)calls.size(),
		(int)regions.size(), stay, bad);
	return bad ? 1 : 0;
}
