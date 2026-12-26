/*
 *  test_oracle.cpp - The state machine's answers against Apple's OpenGL 1.2.4
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Makes the calls of tools/gl/oracle_cases.py (oracle_steps.inc, which
 *  run.sh writes with "tools/gl/mkgloracle.py --inc FILE") on the state machine
 *  (SheepRazor/src/opengl/gl_*.cpp), built around a pretend guest and a
 *  pretend GPU, and prints for each what mkgloracle.py's guest program
 *  keeps: what the call returned, what glGetError said after it, and the
 *  memory it wrote.
 *
 *    test_oracle                         print the lines
 *    test_oracle APPLE EXCEPTIONS        compare them with APPLE
 *
 *  APPLE is oracle_apple.txt: the same calls made in a Mac OS 9.2.2 guest
 *  with Apple's own OpenGLLibrary 1.2.4 and its software renderer
 *  ("mkgloracle.py --read"). A line of ours that differs from Apple's
 *  must match a line of EXCEPTIONS (oracle_exceptions.txt): a pattern for
 *  the step's text, in which * stands for anything, a tab, and the
 *  reason. A pattern that starts with a digit is for the whole line, step
 *  number first: for a step that reads like others which do not differ. An exception that no differing line needs is a failure too, so
 *  that they come out when the difference is gone.
 *
 *  The agl calls and glGetString are opengl.cpp's: they are in APPLE and
 *  are not made here.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "../../SheepRazor/src/gpu/gpu.h"
#include "../../SheepRazor/src/opengl/gl_context.h"

#include <stdarg.h>
#include <string>
#include <vector>

// --- The pretend guest ---

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 8 << 20;
uint8 *guest_memory;

namespace gl {
void Note(const char *, ...) {}
void Missing(const char *) {}
}

// --- The pretend GPU: it takes everything and draws nothing ---

static int fake_target, fake_texture;

namespace gpu {

void Forbid(const char *) {}
bool Available() { return true; }
const char *DriverName() { return "pretend"; }
int TextureUnits() { return 2; }
bool Volumes() { return true; }
bool Combiners() { return true; }
void PrepareCombiners() {}
void *TextureNew3D(int, int, int, int) { return NULL; }
void TextureUpdateBox(void *, int, int, int, int, int, int, int, const uint32 *) {}

void *TargetNew(int, int, bool) { return &fake_target; }
bool TargetHasStencil(void *) { return false; }
void TargetDelete(void *) {}
void *TargetNewColor(void *) { return &fake_target; }
void *TextureNew(int, int, const uint32_t *) { return &fake_texture; }
void TextureUpdate(void *, int, int, const uint32_t *) {}
void *TextureNewLevels(int, int, int) { return &fake_texture; }
void TextureUpdateRect(void *, int, int, int, int, int, const uint32_t *) {}
void TextureUpdateFresh(void *, int, int, int, int, const uint32_t *) {}
void TextureDelete(void *) {}
void Draw(void *, const State &, const Vertex *, int, const VertexMore *) {}
void DrawCovered(void *, const State &, const Vertex *, const Cover *, int) {}
void Clear(void *, bool, bool, const float *, bool, uint8_t) {}
void Discard(void *) {}
void Flush(void *) {}
void Wait(void *) {}
bool Finish(void *, uint32_t *) { return false; }
bool FinishRect(void *, uint32_t *, int, int, int, int) { return false; }
bool FinishLater(void *) { return false; }
const uint32_t *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

}

// --- The steps ---

struct OArg {
	char kind;			// i integer, f floating point, b blob, o output, r an earlier output
	uint32 u;
	double d;
	char type;			// Of an output's values
};
struct OStep {
	const char *label;	// NULL: a call that is not the state machine's
	int f;
	char ret;
	int err;
	OArg args[12];
};

#define I(v) {'i', v, 0, 0}
#define F(v) {'f', 0, v, 0}
#define B(n) {'b', n, 0, 0}
#define O(n, t) {'o', n, 0, t}
#define R(at) {'r', at, 0, 0}

#define ORACLE_DIGEST(d) static const uint32 oracle_digest = d;
#define ORACLE_BLOB(n, ...)
#define ORACLE_STEP(label, fn, ret, err, ...)
#define ORACLE_SKIP(n)
#include "oracle_steps.inc"
#undef ORACLE_DIGEST
#undef ORACLE_BLOB
#define ORACLE_DIGEST(d)
#define ORACLE_BLOB(n, ...) static const uint8 blob_##n[] = __VA_ARGS__;
#include "oracle_steps.inc"
#undef ORACLE_BLOB
#define ORACLE_BLOB(n, ...) {blob_##n, sizeof(blob_##n)},
static const struct { const uint8 *p; size_t size; } blobs[] = {
#include "oracle_steps.inc"
	{NULL, 0}
};
#undef ORACLE_BLOB
#undef ORACLE_STEP
#undef ORACLE_SKIP
#define ORACLE_BLOB(n, ...)
#define ORACLE_STEP(label, fn, ret, err, ...) {label, gl::F_##fn, ret, err, __VA_ARGS__},
#define ORACLE_SKIP(n) {NULL, 0, 'v', 0, {{'s', n, 0, 0}}},
static const OStep steps[] = {
#include "oracle_steps.inc"
};

static int out_size(char type)
{
	return type == 'd' ? 8 : type == 'b' ? 1 : type == 'h' ? 2 : 4;
}

static int out_bytes(const OArg &a)
{
	return ((int)a.u * out_size(a.type) + 3) & ~3;
}

// buf: 16 characters or more
static const char *error_name(uint32 e, char *buf)
{
	switch (e) {
	case 0: return "0";
	case 0x500: return "INVALID_ENUM";
	case 0x501: return "INVALID_VALUE";
	case 0x502: return "INVALID_OPERATION";
	case 0x503: return "STACK_OVERFLOW";
	case 0x504: return "STACK_UNDERFLOW";
	case 0x505: return "OUT_OF_MEMORY";
	}
	snprintf(buf, 16, "0x%x", e);
	return buf;
}

// The values of an output, as mkgloracle.py's show_values() prints them
static std::string show_values(uint32 at, char type, int count)
{
	const int size = out_size(type);
	std::vector<std::string> v;
	for (int i = 0; i < count; i++) {
		const uint8 *p = Mac2HostAddr(at + i * size);
		bool unwritten = true;
		for (int k = 0; k < size; k++)
			unwritten = unwritten && p[k] == 0xee;
		char buf[64];
		if (unwritten)
			strcpy(buf, "-");
		else if (type == 'i')
			snprintf(buf, sizeof(buf), "%d", (int32)ReadMacInt32(at + i * size));
		else if (type == 'x')
			snprintf(buf, sizeof(buf), "0x%x", ReadMacInt32(at + i * size));
		else if (type == 'p')
			strcpy(buf, ReadMacInt32(at + i * size) ? "set" : "0");
		else if (type == 'f') {
			const uint32 u = ReadMacInt32(at + i * size);
			float f;
			memcpy(&f, &u, 4);
			snprintf(buf, sizeof(buf), "%.6g", (double)f);
		} else if (type == 'd') {
			const uint64 u = (uint64)ReadMacInt32(at + i * size) << 32 | ReadMacInt32(at + i * size + 4);
			double d;
			memcpy(&d, &u, 8);
			snprintf(buf, sizeof(buf), "%.10g", d);
		} else if (type == 'h')
			snprintf(buf, sizeof(buf), "%d", ReadMacInt16(at + i * size));
		else
			snprintf(buf, sizeof(buf), "%d", p[0]);
		v.push_back(buf);
	}
	std::string s = "[";
	for (size_t i = 0; i < v.size();) {
		size_t j = i;
		while (j < v.size() && v[j] == v[i])
			j++;
		if (i)
			s += " ";
		if (j - i >= 4) {
			char buf[32];
			snprintf(buf, sizeof(buf), " x%d", (int)(j - i));
			s += v[i] + buf;
			i = j;
		} else
			s += v[i++];
	}
	return s + "]";
}

static std::vector<std::string> run()
{
	const size_t count = sizeof(steps) / sizeof(steps[0]);
	// The blobs, then the answers
	uint32 next = guest_base + 0x1000;
	std::vector<uint32> blob_at;
	for (size_t i = 0; blobs[i].p; i++) {
		next = (next + 7) & ~7;
		blob_at.push_back(next);
		memcpy(Mac2HostAddr(next), blobs[i].p, blobs[i].size);
		next += (uint32)blobs[i].size;
	}
	const uint32 record = (next + 15) & ~15;
	memset(Mac2HostAddr(record), 0xee, RAMSize - (record - guest_base));

	gl::Shared *shared = gl::SharedNew();
	gl::Format format;
	format.double_buffer = true;
	format.color = 32;
	format.alpha = 0;
	format.depth = 16;
	format.stencil = 0;
	gl::Context *ctx = gl::ContextNew(shared, format);
	gl::ContextSetSize(ctx, 320, 240);

	// The values the calls write are put into the lines at the end, as the
	// guest program sends them: a later call may write over an earlier one's
	struct Shown { uint32 at; char type; int n; };
	std::vector<std::vector<Shown> > shown;
	std::vector<std::string> lines;
	uint32 at = record;
	for (size_t n = 0; n < count; n++) {
		const OStep &st = steps[n];
		if (!st.label) {		// A step of the guest program only: its answers' place stays
			lines.push_back("");
			shown.push_back(std::vector<Shown>());
			at += st.args[0].u;
			continue;
		}
		const int ret_bytes = st.ret == 'v' ? 0 : 4;
		uint32 out = at + ret_bytes + (st.err ? 4 : 0);
		gl::Arg a[16];
		memset(a, 0, sizeof(a));
		for (int i = 0; i < 12 && st.args[i].kind; i++) {
			const OArg &x = st.args[i];
			switch (x.kind) {
			case 'i': a[i].u = x.u; break;
			case 'f': a[i].d = x.d; break;
			case 'b': a[i].u = blob_at[x.u]; break;
			case 'o': a[i].u = out; out += out_bytes(x); break;
			case 'r': a[i].u = record + x.u; break;
			}
		}
		const uint32 r = gl::ContextCall(ctx, st.f, a);
		// Apple's has no 3D textures and refuses to bind one; ours makes the
		// name a 3D texture (OpenGL 1.2.1, 3.8.12). The step's answer differs
		// (oracle_exceptions.txt); the name is freed again here, so that the
		// steps after it find the names Apple's had.
		if (st.f == gl::F_glBindTexture && a[0].u == 0x806f && a[1].u != 0) {
			gl::Arg undo[16];
			memset(undo, 0, sizeof(undo));
			const uint32 name_at = guest_base + RAMSize - 16;
			const uint32 was = ReadMacInt32(name_at);
			WriteMacInt32(name_at, a[1].u);
			undo[0].u = 1;
			undo[1].u = name_at;
			gl::ContextCall(ctx, gl::F_glDeleteTextures, undo);
			WriteMacInt32(name_at, was);
		}
		char buf[64], num[32];
		std::string line, sep;
		snprintf(buf, sizeof(buf), "%04d ", (int)n);
		line = std::string(buf) + st.label + " -> ";
		if (st.ret != 'v') {
			if (st.ret == 'b')
				snprintf(buf, sizeof(buf), "ret=%d", r & 0xff);
			else if (st.ret == 'p')
				snprintf(buf, sizeof(buf), "ret=%s", r ? "set" : "0");
			else if (st.ret == 'i')
				snprintf(buf, sizeof(buf), "ret=%d", (int32)r);
			else if (st.f == gl::F_glGetError)
				snprintf(buf, sizeof(buf), "ret=%s", error_name(r, num));
			else
				snprintf(buf, sizeof(buf), "ret=0x%x", r);
			line += buf;
			sep = "; ";
		}
		if (st.err) {
			gl::Arg none[16];
			memset(none, 0, sizeof(none));
			line += sep + "err=" + error_name(gl::ContextCall(ctx, gl::F_glGetError, none), num);
			sep = "; ";
		}
		uint32 o = at + ret_bytes + (st.err ? 4 : 0);
		std::vector<Shown> values;
		for (int i = 0; i < 12 && st.args[i].kind; i++)
			if (st.args[i].kind == 'o') {
				const Shown s = {o, st.args[i].type, (int)st.args[i].u};
				values.push_back(s);
				o += out_bytes(st.args[i]);
			}
		lines.push_back(line);
		shown.push_back(values);
		at = o;
	}
	for (size_t n = 0; n < lines.size(); n++)
		for (size_t i = 0; i < shown[n].size(); i++) {
			const bool first = lines[n].size() >= 4 && lines[n].compare(lines[n].size() - 4, 4, " -> ") == 0;
			lines[n] += (first ? "" : "; ") + show_values(shown[n][i].at, shown[n][i].type, shown[n][i].n);
		}
	gl::ContextDelete(ctx);
	gl::SharedDelete(shared);
	return lines;
}

// Whether text matches a pattern in which * stands for any characters
static bool matches(const char *pattern, const char *text)
{
	if (*pattern == 0)
		return *text == 0;
	if (*pattern == '*') {
		for (const char *t = text;; t++) {
			if (matches(pattern + 1, t))
				return true;
			if (*t == 0)
				return false;
		}
	}
	return *pattern == *text && matches(pattern + 1, text + 1);
}

static std::vector<std::string> read_lines(const char *path)
{
	std::vector<std::string> out;
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_oracle: cannot read %s\n", path);
		exit(2);
	}
	std::string line;
	for (int ch; (ch = fgetc(f)) != EOF;) {
		if (ch == '\n') {
			out.push_back(line);
			line.clear();
		} else if (ch != '\r')
			line += (char)ch;
	}
	if (!line.empty())
		out.push_back(line);
	fclose(f);
	return out;
}

int main(int argc, char **argv)
{
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	const std::vector<std::string> ours = run();
	if (argc < 3) {
		for (const std::string &l : ours)
			if (!l.empty())
				printf("%s\n", l.c_str());
		return 0;
	}
	const std::vector<std::string> apple = read_lines(argv[1]), exc = read_lines(argv[2]);
	char want[64];
	snprintf(want, sizeof(want), "oracle_cases.py digest %08x", oracle_digest);
	if (apple.empty() || apple[0].find(want) == std::string::npos) {
		printf("FAIL  oracle: %s was measured with another oracle_cases.py than oracle_steps.inc was made from\n", argv[1]);
		return 1;
	}
	if (apple.size() != ours.size() + 1) {
		printf("FAIL  oracle: %s has %d steps, oracle_steps.inc %d\n", argv[1], (int)apple.size() - 1, (int)ours.size());
		return 1;
	}
	std::vector<std::string> patterns;
	for (const std::string &e : exc)
		if (!e.empty() && e[0] != '#')
			patterns.push_back(e.substr(0, e.find('\t')));
	std::vector<int> used(patterns.size(), 0);
	int same = 0, excepted = 0, failures = 0;
	for (size_t n = 0; n < ours.size(); n++) {
		if (ours[n].empty())
			continue;
		if (ours[n] == apple[n + 1]) {
			same++;
			continue;
		}
		// The step's text without its number
		const char *line = ours[n].c_str(), *text = strchr(line, ' ');
		text = text ? text + 1 : line;
		bool known = false;
		for (size_t k = 0; k < patterns.size(); k++)
			if (matches(patterns[k].c_str(), patterns[k][0] >= '0' && patterns[k][0] <= '9' ? line : text)) {
				used[k]++;
				known = true;
				break;
			}
		if (known)
			excepted++;
		else if (failures++ < 40)
			printf("FAIL  oracle\n  Apple: %s\n  ours:  %s\n", apple[n + 1].c_str(), ours[n].c_str());
	}
	for (size_t k = 0; k < patterns.size(); k++)
		if (!used[k]) {
			printf("FAIL  oracle: no step needs the exception \"%s\"\n", patterns[k].c_str());
			failures++;
		}
	printf("oracle: %d calls answered as Apple's OpenGL 1.2.4 answers, %d differ as oracle_exceptions.txt says, %d failures\n",
		same, excepted, failures);
	return failures != 0;
}
