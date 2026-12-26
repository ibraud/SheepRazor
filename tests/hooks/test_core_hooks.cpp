/*
 *  test_core_hooks.cpp - the tables through which the core calls its services
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
 *  GNU GPL, version 2 or later.
 *
 *  SheepRazor/src/core_hooks.cpp, built as it is: with no service
 *  registered every entry can be called and says "nothing here"; a
 *  registered table is the one called; registering NULL puts the idle
 *  table back; the state the core tests on its hot paths follows the
 *  setters. The core calls every entry without testing it, so an entry
 *  left NULL in the idle table would be a crash in a build without the
 *  service: the first test walks the tables as arrays of pointers.
 */

#include "sysdeps.h"
#include "core_hooks.h"

#include <stdarg.h>

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

struct powerpc_registers { uint32 gpr[32]; };
struct M68kRegisters { uint32 d[8], a[8]; };

static int calls[29];
static char logged[64];

static bool t_detect(void) { calls[0]++; core_hooks::SetNewWorldActive(true); return true; }
static uint32 t_version(void) { calls[1]++; return 0x0228; }
static bool t_patch(void) { calls[2]++; return true; }
static uint32 t_start(powerpc_registers *r) { calls[3]++; r->gpr[3] = 7; core_hooks::SetNewWorldRomShadow(0xffc00000, 0x400000); return 0x1234; }
static bool t_reset(void) { calls[4]++; return true; }
static void t_trap(powerpc_registers *r) { calls[5]++; r->gpr[4] = 8; }
static bool t_syscall(powerpc_registers *) { calls[6]++; return true; }
static void t_interrupt(powerpc_registers *, bool nested) { calls[7] += nested ? 1 : 100; }
static void t_kick(void) { calls[8]++; }
static uint32 t_pending(void) { calls[9]++; return 0x21; }
static void t_ack(uint32 flag) { calls[10] += flag; }
static void t_ins(void) { calls[25]++; }
static void t_prime(uint32 tm, int32 us) { calls[11] += tm + us; }
static bool t_tick(void) { calls[12]++; return true; }
static bool t_snd_start(void) { calls[13]++; return true; }
static uint32 t_snd_addr(int n) { calls[14]++; return 0x80000000 + n; }
static uint32 t_snd_set(void) { calls[15]++; return 5; }
static uint32 t_snd_member(int n) { calls[16]++; return 10 + n; }
static bool t_snd_pending(void) { calls[17]++; return true; }
static void t_snd_irq(void) { calls[18]++; }
static bool t_slice_due(void) { calls[23]++; return true; }
static uint32 t_macio(void) { calls[24]++; return 0x80000000; }
static bool t_kept(void) { calls[26]++; return true; }
static void t_pm_call(M68kRegisters *r) { calls[27]++; r->a[7] -= 20; }
static void t_pm_return(M68kRegisters *r) { calls[28]++; r->a[7] += 12; }

static const NewWorldHooks test_newworld = {
	t_detect, t_version, t_patch, t_start, t_reset, t_trap, t_syscall, t_interrupt, t_kick, t_pending, t_ack,
	t_ins, t_prime, t_tick, t_snd_start, t_snd_addr, t_snd_set, t_snd_member, t_snd_pending, t_snd_irq,
	t_slice_due, t_macio, t_kept, t_pm_call, t_pm_return
};

static void s_reset(void) { calls[19]++; }
static void s_wne(uint32 sp) { calls[20] += sp; }
static void s_filter(const M68kRegisters *r) { calls[21] += r->d[0]; }
static void s_error(const M68kRegisters *r) { calls[22] += r->d[0]; }
static void s_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(logged, sizeof(logged), fmt, ap);
	va_end(ap);
}

static const SeamlessHooks test_seamless = { s_reset, s_wne, s_filter, s_error, s_log };

// A table of function pointers only: no entry is NULL
template <class T> static bool all_set(const T *table)
{
	typedef void (*fn)(void);
	const fn *p = (const fn *)table;
	for (size_t i = 0; i < sizeof(T) / sizeof(fn); i++)
		if (!p[i])
			return false;
	return true;
}

// Every entry of the idle tables, called: nothing happens, nothing is there
static void test_idle(void)
{
	powerpc_registers r;
	M68kRegisters m;
	memset(&r, 0x55, sizeof(r));
	memset(&m, 0x55, sizeof(m));
	const powerpc_registers r0 = r;
	const NewWorldHooks *n = core_hooks::newworld;
	CHECK(n != NULL && all_set(n));
	CHECK(!NewWorldActive());
	CHECK(core_hooks::newworld_state.rom_shadow_size == 0);
	CHECK(!n->detect() && !NewWorldActive());
	CHECK(n->nanokernel_version() == 0);
	CHECK(!n->patch_rom());
	CHECK(n->start(&r) == 0);
	CHECK(!n->guest_reset());
	n->trap(&r);
	CHECK(!n->syscall(&r));
	n->interrupt(&r, false);
	CHECK(!n->slice_due());
	CHECK(n->macio_base() == 0);
	CHECK(!n->context_kept());
	n->kick();
	CHECK(n->irq_pending() == 0);
	n->irq_acknowledge(1);
	n->note_ins_time();
	n->note_prime_time(1, 2);
	CHECK(!n->tick_task_runs());
	CHECK(!n->sound_start());
	CHECK(n->sound_address(0) == 0 && n->sound_address(2) == 0);
	CHECK(n->sound_interrupt_set() == 0 && n->sound_interrupt_member(1) == 0);
	CHECK(!n->sound_irq_pending());
	n->sound_interrupt();
	CHECK(memcmp(&r, &r0, sizeof(r)) == 0);
	const M68kRegisters m0 = m;
	n->pm_info_call(&m);
	n->pm_info_return(&m);
	CHECK(memcmp(&m, &m0, sizeof(m)) == 0);

	const SeamlessHooks *s = core_hooks::seamless;
	CHECK(s != NULL && all_set(s));
	s->guest_reset();
	s->wait_next_event(100);
	s->event_filter(&m);
	s->sys_error(&m);
	s->debug_log("nobody %d", 1);
	for (size_t i = 0; i < sizeof(calls) / sizeof(calls[0]); i++)
		CHECK(calls[i] == 0);
	CHECK(logged[0] == 0);
}

static void test_registered(void)
{
	const NewWorldHooks *idle_n = core_hooks::newworld;
	const SeamlessHooks *idle_s = core_hooks::seamless;
	CHECK(all_set(&test_newworld) && all_set(&test_seamless));
	core_hooks::RegisterNewWorld(&test_newworld);
	core_hooks::RegisterSeamless(&test_seamless);
	CHECK(core_hooks::newworld == &test_newworld && core_hooks::seamless == &test_seamless);

	// Registering alone does not make the machine a NewWorld one: detect does
	CHECK(!NewWorldActive());
	powerpc_registers r;
	memset(&r, 0, sizeof(r));
	CHECK(core_hooks::newworld->detect() && NewWorldActive());
	CHECK(core_hooks::newworld->nanokernel_version() == 0x0228);
	CHECK(core_hooks::newworld->patch_rom());
	CHECK(core_hooks::newworld->start(&r) == 0x1234 && r.gpr[3] == 7);
	CHECK(core_hooks::newworld_state.rom_shadow_base == 0xffc00000 && core_hooks::newworld_state.rom_shadow_size == 0x400000);
	CHECK(core_hooks::newworld->guest_reset());
	core_hooks::newworld->trap(&r);
	CHECK(r.gpr[4] == 8);
	CHECK(core_hooks::newworld->syscall(&r));
	core_hooks::newworld->interrupt(&r, true);
	CHECK(core_hooks::newworld->slice_due());
	CHECK(core_hooks::newworld->macio_base() == 0x80000000);
	CHECK(core_hooks::newworld->context_kept());
	core_hooks::newworld->kick();
	CHECK(core_hooks::newworld->irq_pending() == 0x21);
	core_hooks::newworld->irq_acknowledge(0x20);
	core_hooks::newworld->note_ins_time();
	core_hooks::newworld->note_prime_time(1000, -500);
	CHECK(core_hooks::newworld->tick_task_runs());
	CHECK(core_hooks::newworld->sound_start());
	CHECK(core_hooks::newworld->sound_address(2) == 0x80000002);
	CHECK(core_hooks::newworld->sound_interrupt_set() == 5 && core_hooks::newworld->sound_interrupt_member(2) == 12);
	CHECK(core_hooks::newworld->sound_irq_pending());
	core_hooks::newworld->sound_interrupt();
	M68kRegisters pm;
	memset(&pm, 0, sizeof(pm));
	pm.a[7] = 0x1000;
	core_hooks::newworld->pm_info_call(&pm);
	CHECK(pm.a[7] == 0x1000 - 20);
	core_hooks::newworld->pm_info_return(&pm);
	CHECK(pm.a[7] == 0x1000 - 8);
	CHECK(calls[27] == 1 && calls[28] == 1);
	static const int want[19] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0x20, 500, 1, 1, 1, 1, 1, 1, 1 };
	for (int i = 0; i < 19; i++)
		CHECK(calls[i] == want[i]);
	CHECK(calls[23] == 1 && calls[24] == 1 && calls[25] == 1 && calls[26] == 1);

	M68kRegisters m;
	memset(&m, 0, sizeof(m));
	m.d[0] = 28;
	core_hooks::seamless->guest_reset();
	core_hooks::seamless->wait_next_event(0x4000);
	core_hooks::seamless->event_filter(&m);
	core_hooks::seamless->sys_error(&m);
	core_hooks::seamless->debug_log("pc %08x app '%.*s'", 0x1234u, 3, "Finder");
	CHECK(calls[19] == 1 && calls[20] == 0x4000 && calls[21] == 28 && calls[22] == 28);
	CHECK(strcmp(logged, "pc 00001234 app 'Fin'") == 0);

	// NULL puts the idle tables back; the state is the service's to clear
	core_hooks::RegisterNewWorld(NULL);
	core_hooks::RegisterSeamless(NULL);
	CHECK(core_hooks::newworld == idle_n && core_hooks::seamless == idle_s);
	CHECK(NewWorldActive());
	core_hooks::SetNewWorldActive(false);
	core_hooks::SetNewWorldRomShadow(0, 0);
	CHECK(!NewWorldActive() && core_hooks::newworld_state.rom_shadow_size == 0);
	CHECK(!core_hooks::newworld->detect() && !NewWorldActive());
}

int main(void)
{
	test_idle();
	test_registered();
	printf("core hooks: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
