// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
//
// Tests of the DBDMA output channel and the AWACS codec's registers
// (SheepRazor/src/include/dbdma_channel.h) on command lists of their own:
// no emulator, no thread, no audio output. fake_dbdma.h is the machine.
//
// Build and run: tests/newworld/run.sh

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "fake_dbdma.h"

static int failures = 0;
static int checks = 0;

#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Conditions of a command's interrupt and branch
enum { NEVER = 0, IF_MATCH = 1, IF_NOT = 2, ALWAYS = 3 };

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

// A command at `at` in RAM: 16 bytes, little-endian
static void command(uint32_t at, int op, uint32_t count, uint32_t addr, uint32_t dep = 0, int irq = NEVER, int branch = NEVER)
{
	wr32(C::ram + at, ((uint32_t)op << 28) | (irq << 20) | (branch << 18) | count);
	wr32(C::ram + at + 4, addr);
	wr32(C::ram + at + 8, dep);
	wr32(C::ram + at + 12, 0xdeadbeef);
}

static uint32_t result(uint32_t at) { return rd32(C::ram + at + 12); }
static uint32_t reg(int r) { return rd32(C::regs + r); }
static void set_reg(int r, uint32_t v) { wr32(C::regs + r, v); }

// Samples that say where they are
static void samples(uint32_t at, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++)
		C::ram[at + i] = (uint8_t)((at + i) * 7 + ((at + i) >> 8));
}

static bool same(const uint8_t *out, uint32_t at, uint32_t len)
{
	return memcmp(out, C::ram + at, len) == 0;
}

// Start the channel at a command list
static void start(uint32_t list)
{
	set_reg(DB_CMDPTR, list);
	CHECK(C::control((uint32_t)DB_RUN << 16 | DB_RUN) == 1);
}

static uint8_t out[8192];
static bool irq;


static void test_control(void)
{
	C::reset();
	uint32_t v;
	CHECK(!C::take_control(v));
	set_reg(DB_CONTROL, 0x80008000);
	CHECK(C::take_control(v) && v == 0x80008000 && reg(DB_CONTROL) == 0);
	CHECK(!C::take_control(v));

	// Run: active, from the command pointer the guest wrote
	command(0x100, DB_NOP, 0, 0);
	set_reg(DB_CMDPTR, 0x100);
	CHECK(C::control(v) == 1);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE) && reg(DB_STATUS) == (DB_RUN | DB_ACTIVE) && C::pc() == 0x100);
	CHECK(C::counts().starts == 1);

	// Only the masked bits change; the low byte is the guest's
	CHECK(C::control(0x00ff0000 | 0x8055) == 0);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE | 0x55));
	CHECK(C::control(0x000f0000) == 0);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE | 0x50));

	// Pause holds it; flush is done at once and never reads back
	CHECK(C::control((uint32_t)DB_PAUSE << 16 | DB_PAUSE) == 0);
	CHECK(C::status() == (DB_RUN | DB_PAUSE | 0x50) && reg(DB_STATUS) == C::status());
	CHECK(C::run(out, 64, irq) == 0 && C::counts().commands == 0);
	CHECK(C::control((uint32_t)(DB_PAUSE | DB_FLUSH) << 16 | DB_FLUSH) == 0);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE | 0x50));

	// Stopped by the guest
	CHECK(C::control((uint32_t)DB_RUN << 16) == 2);
	CHECK(C::status() == 0x50 && reg(DB_STATUS) == 0x50 && C::counts().stops == 1);
	CHECK(C::control((uint32_t)DB_RUN << 16) == 0);				// it was stopped already
	CHECK(C::counts().stops == 1);

	// Run while running: started again, from the pointer as it is now
	start(0x100);
	set_reg(DB_CMDPTR, 0x200);
	CHECK(C::control((uint32_t)DB_RUN << 16 | DB_RUN) == 1);
	CHECK(C::pc() == 0x200 && C::counts().starts == 3 && C::counts().stops == 1);
}

static void test_output(void)
{
	C::reset();
	samples(0x1000, 0x300);
	command(0x100, DB_OUTPUT_MORE, 0x100, 0x1000);
	command(0x110, DB_OUTPUT_LAST, 0x200, 0x1100);
	command(0x120, DB_STOP, 0, 0);
	start(0x100);

	// As many bytes as asked for, across commands and in the middle of one
	CHECK(C::run(out, 0x80, irq) == 0x80 && same(out, 0x1000, 0x80) && !irq);
	CHECK(C::pc() == 0x100 && result(0x100) == 0xdeadbeef && C::counts().buffers == 0);
	CHECK(C::run(out, 0x100, irq) == 0x100 && same(out, 0x1080, 0x100));
	CHECK(C::pc() == 0x110 && reg(DB_CMDPTR) == 0x110 && C::counts().buffers == 1);
	CHECK(result(0x100) == (uint32_t)(DB_RUN | DB_ACTIVE) << 16);	// xferStatus, and nothing left

	// The rest, and the STOP: the channel waits there
	CHECK(C::run(out, sizeof(out), irq) == 0x180 && same(out, 0x1180, 0x180) && !irq);
	CHECK(C::pc() == 0x120 && C::status() == DB_RUN && reg(DB_STATUS) == DB_RUN);
	CHECK(C::counts().commands == 2 && C::counts().buffers == 2 && C::counts().bytes == 0x300 && C::counts().stop_cmds == 1);
	CHECK(C::run(out, sizeof(out), irq) == 0);

	// Woken with the STOP still there: it stops again. With a command in
	// its place, it goes on.
	CHECK(C::control((uint32_t)DB_WAKE << 16 | DB_WAKE) == 0);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE));
	CHECK(C::run(out, sizeof(out), irq) == 0 && C::status() == DB_RUN && C::counts().stop_cmds == 2);
	command(0x120, DB_OUTPUT_LAST, 0x10, 0x1000);
	command(0x130, DB_STOP, 0, 0);
	CHECK(C::control((uint32_t)DB_WAKE << 16 | DB_WAKE) == 0);
	CHECK(C::run(out, sizeof(out), irq) == 0x10 && same(out, 0x1000, 0x10) && C::pc() == 0x130);
	CHECK(C::counts().stop_cmds == 3 && C::counts().faults == 0);
}

// The list the sound plug-in writes: two halves of 12 buffers of 176
// bytes, each half begun by a LOAD_QUAD and ended by a STORE_QUAD that
// interrupts and a gate that is a STOP until the client has refilled the
// other half; the second gate branches back to the start
static void test_plugin_list(void)
{
	C::reset();
	const uint32_t LIST = 0x100, BUF = 0x2000, SCRATCH = 0x4000;
	uint32_t at = LIST, gate[2];
	for (int half = 0; half < 2; half++) {
		command(at, DB_LOAD_QUAD, 4, SCRATCH); at += 16;
		for (int i = 0; i < 12; i++) {
			command(at, DB_OUTPUT_LAST, 176, BUF + (half * 12 + i) * 176); at += 16;
		}
		command(at, DB_STORE_QUAD, 4, SCRATCH + 4, 0x11223344 + half, ALWAYS); at += 16;
		gate[half] = at;
		command(at, DB_STOP, 0, 0); at += 16;
	}
	samples(BUF, 24 * 176);
	wr32(C::ram + SCRATCH, 0xcafe0001);
	start(LIST);

	// The first half, a millisecond's worth at a time (44 frames of 4 bytes)
	uint32_t got = 0;
	int calls;
	irq = false;
	for (calls = 0; !irq && calls < 100; calls++) {
		const int n = C::run(out, 176, irq);
		CHECK(same(out, BUF + got, n));
		got += n;
	}
	CHECK(got == 12 * 176 && irq && calls == 13);		// the interrupt comes with the call after the last samples
	// The STORE_QUAD that interrupts has run, and the gate after it: stopped there
	CHECK(rd32(C::ram + SCRATCH + 4) == 0x11223344 && rd32(C::ram + LIST + 8) == 0xcafe0001);
	CHECK(C::pc() == gate[0] && C::status() == DB_RUN && C::counts().stop_cmds == 1);
	CHECK(C::counts().commands == 14 && C::counts().buffers == 12);

	// The handler opens the gate (a NOP) and wakes the channel: the second half
	command(gate[0], DB_NOP, 0, 0);
	CHECK(C::control((uint32_t)DB_WAKE << 16 | DB_WAKE) == 0);
	got = 0;
	irq = false;
	for (calls = 0; !irq && calls < 100; calls++) {
		const int n = C::run(out, 4096, irq);
		CHECK(same(out, BUF + 12 * 176 + got, n));
		got += n;
	}
	CHECK(got == 12 * 176 && irq && calls == 1);
	CHECK(rd32(C::ram + SCRATCH + 4) == 0x11223345 && C::pc() == gate[1]);

	// The second gate open, branching back: round again, the gate behind it shut
	command(gate[0], DB_STOP, 0, 0);
	command(gate[1], DB_NOP, 0, 0, LIST, NEVER, ALWAYS);
	CHECK(C::control((uint32_t)DB_WAKE << 16 | DB_WAKE) == 0);
	CHECK(C::run(out, 4096, irq) == 12 * 176 && irq && same(out, BUF, 12 * 176));
	CHECK(C::pc() == gate[0] && (C::status() & DB_BT) && reg(DB_STATUS) == C::status());
	CHECK(C::counts().buffers == 36 && C::counts().bytes == 36 * 176 && C::counts().faults == 0);
}

static void test_interrupts_and_branches(void)
{
	C::reset();
	samples(0x1000, 0x40);

	// After a command that interrupts, commands that move no samples still
	// run; the next that would waits for the handler
	command(0x100, DB_OUTPUT_LAST, 0x10, 0x1000, 0, ALWAYS);
	command(0x110, DB_NOP, 0, 0);
	command(0x120, DB_OUTPUT_LAST, 0x10, 0x1010);
	command(0x130, DB_STOP, 0, 0);
	start(0x100);
	CHECK(C::run(out, 0x100, irq) == 0x10 && irq && C::pc() == 0x120 && C::counts().commands == 2);
	CHECK(C::run(out, 0x100, irq) == 0x10 && !irq && same(out, 0x1010, 0x10) && C::pc() == 0x130);

	// Conditions test the status's low byte against the select register: mask in the high half, value in the low
	command(0x200, DB_NOP, 0, 0, 0x300, IF_MATCH, IF_MATCH);
	command(0x210, DB_NOP, 0, 0, 0x300, IF_NOT, IF_NOT);
	command(0x220, DB_STOP, 0, 0);
	command(0x300, DB_STOP, 0, 0);
	set_reg(DB_INT_SELECT, 0x000f0005);
	set_reg(DB_BRANCH_SELECT, 0x00f00030);
	start(0x200);
	CHECK(C::control(0x00ff0000 | 0x25) == 0);					// interrupt bits match, branch bits do not
	CHECK(C::run(out, 0x100, irq) == 0 && irq && C::pc() == 0x300);	// 0x200: irq; 0x210: branch
	CHECK((C::status() & DB_BT) && C::counts().commands == 5);
	start(0x200);
	CHECK(!(C::status() & DB_BT));
	CHECK(C::control(0x00ff0000 | 0x36) == 0);					// the other way round
	CHECK(C::run(out, 0x100, irq) == 0 && !irq && C::pc() == 0x300);	// 0x200: no irq, and the branch at once
	CHECK((C::status() & DB_BT) && C::counts().commands == 6);
	start(0x210);
	CHECK(C::control(0x00ff0000 | 0x35) == 0);					// both match: 0x210 does neither
	CHECK(C::run(out, 0x100, irq) == 0 && !irq && C::pc() == 0x220);

	// A list that never moves a sample nor stops is left after 4096 commands
	command(0x400, DB_NOP, 0, 0, 0x400, NEVER, ALWAYS);
	start(0x400);
	const unsigned long before = C::counts().commands;
	CHECK(C::run(out, 0x100, irq) == 0 && C::counts().commands == before + 4096 && (C::status() & DB_ACTIVE));
}

static void test_other_commands(void)
{
	C::reset();
	// Quads of 4, 2 and 1 bytes; their third word is data, not a branch
	wr32(C::ram + 0x800, 0xa1b2c3d4);
	command(0x100, DB_LOAD_QUAD, 4, 0x800, 0x77777777, NEVER, ALWAYS);
	command(0x110, DB_LOAD_QUAD, 2, 0x800, 0x77777777);
	command(0x120, DB_LOAD_QUAD, 1, 0x800, 0x77777777);
	command(0x130, DB_STORE_QUAD, 4, 0x810, 0x01020304);
	command(0x140, DB_STORE_QUAD, 2, 0x820, 0x01020304);
	command(0x150, DB_STORE_QUAD, 0, 0x830, 0x01020304);
	command(0x160, DB_STORE_QUAD, 4, C::REGS + 0x40, 0x5a5a5a5a);	// to a device register
	command(0x170, DB_INPUT_MORE, 0x123, 0x900);
	command(0x180, DB_INPUT_LAST, 0x45, 0x900);
	command(0x190, DB_STOP, 0, 0);
	start(0x100);
	CHECK(C::run(out, 0x100, irq) == 0 && C::pc() == 0x190 && C::counts().commands == 9);
	CHECK(rd32(C::ram + 0x108) == 0xa1b2c3d4 && rd32(C::ram + 0x118) == 0x7777c3d4 && rd32(C::ram + 0x128) == 0x777777d4);
	CHECK(rd32(C::ram + 0x810) == 0x01020304 && rd32(C::ram + 0x820) == 0x0304 && rd32(C::ram + 0x830) == 0x04);
	CHECK(rd32(C::regs + 0x40) == 0x5a5a5a5a);
	const uint32_t st = (uint32_t)(DB_RUN | DB_ACTIVE) << 16;
	CHECK(result(0x100) == st && result(0x130) == st);
	CHECK(result(0x170) == (st | 0x123) && result(0x180) == (st | 0x45));	// nothing came in
	CHECK(C::counts().buffers == 0 && C::counts().bytes == 0);
}

static void test_faults(void)
{
	// A command list outside RAM, also by its last byte
	C::reset();
	start(C::REGS);
	CHECK(C::run(out, 0x100, irq) == 0);
	CHECK(C::status() == (DB_RUN | DB_DEAD) && reg(DB_STATUS) == C::status() && C::counts().faults == 1);
	CHECK(C::run(out, 0x100, irq) == 0 && C::counts().faults == 1);		// dead: it runs nothing
	start(C::RAM_SIZE - 8);
	CHECK(!(C::status() & DB_DEAD));									// run clears it
	CHECK(C::run(out, 0x100, irq) == 0 && (C::status() & DB_DEAD) && C::counts().faults == 2);

	// Samples that are not there
	C::reset();
	command(0x100, DB_OUTPUT_LAST, 0x100, C::RAM_SIZE - 0x80);
	start(0x100);
	CHECK(C::run(out, 0x100, irq) == 0 && C::status() == (DB_RUN | DB_DEAD) && C::pc() == 0x100);
	CHECK(C::counts().faults == 1 && C::counts().commands == 0);
	// The guest clears DEAD: active again, at the same command
	command(0x100, DB_OUTPUT_LAST, 0x80, C::RAM_SIZE - 0x80);
	command(0x110, DB_STOP, 0, 0);
	CHECK(C::control((uint32_t)DB_DEAD << 16) == 0);
	CHECK(C::status() == (DB_RUN | DB_ACTIVE));
	CHECK(C::run(out, 0x100, irq) == 0x80 && C::pc() == 0x110);

	// A quad that is nowhere
	C::reset();
	command(0x100, DB_STORE_QUAD, 4, 0x80000000, 1);
	start(0x100);
	CHECK(C::run(out, 0x100, irq) == 0 && (C::status() & DB_DEAD) && C::counts().faults == 1);
}

static void test_command_pointer(void)
{
	C::reset();
	command(0x100, DB_NOP, 0, 0);
	command(0x110, DB_NOP, 0, 0);
	command(0x120, DB_STOP, 0, 0);
	start(0x100);
	CHECK(C::run(out, 0x100, irq) == 0 && C::pc() == 0x120 && reg(DB_CMDPTR) == 0x120);

	// Once the guest has written there, the register is the guest's
	command(0x120, DB_NOP, 0, 0);
	command(0x130, DB_STOP, 0, 0);
	set_reg(DB_CMDPTR, 0x5000);
	CHECK(C::control((uint32_t)DB_WAKE << 16 | DB_WAKE) == 0);
	CHECK(C::run(out, 0x100, irq) == 0 && C::pc() == 0x130 && reg(DB_CMDPTR) == 0x5000);
}

static void test_codec(void)
{
	static const int rates[8] = {44100, 29400, 22050, 17640, 14700, 11025, 8820, 7350};
	for (uint32_t i = 0; i < 8; i++)
		CHECK(awacs_sample_rate(i << 8 | 0xf0ff) == rates[i]);

	AwacsCodec codec;
	CHECK(codec.volume() == 256);
	CHECK(!codec.write(0));										// what the register reads after a reset
	CHECK(AwacsCodec::reg_of(0x4abc) == 4 && AwacsCodec::data_of(0x4abc) == 0xabc);

	// Attenuation, 1.5 dB a step, the mean of left and right; the register seen last counts
	CHECK(codec.write(0x4000 | 4 << 6 | 4) && codec.volume() == 128);	// -6 dB
	CHECK(!codec.write(0x4000 | 4 << 6 | 4));
	CHECK(codec.write(0x2000 | 15 << 6 | 15) && codec.volume() == 19);	// -22.5 dB
	CHECK(codec.write(0x2000 | 0 << 6 | 8) && codec.volume() == 128);	// 0 and 8: 4 steps
	CHECK(codec.write(0x4000) && codec.volume() == 256);
	CHECK(codec.write(0x0123) && codec.volume() == 256);				// another register: nothing

	// Silent only with both outputs muted
	CHECK(codec.write(0x1080) && codec.volume() == 256);
	CHECK(codec.write(0x1200) && codec.volume() == 256);
	CHECK(codec.write(0x1280) && codec.volume() == 0);
	CHECK(codec.write(0x4000 | 2 << 6 | 2) && codec.volume() == 0);
	CHECK(codec.write(0x1000) && codec.volume() == 181);				// -3 dB
	codec.reset();
	CHECK(codec.volume() == 256);
}

int main(void)
{
	test_control();
	test_output();
	test_plugin_list();
	test_interrupts_and_branches();
	test_other_commands();
	test_faults();
	test_command_pointer();
	test_codec();
	printf("dbdma: %d checks, %s\n", checks, failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
