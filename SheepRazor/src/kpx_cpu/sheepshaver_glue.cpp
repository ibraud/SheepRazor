/*
 *  sheepshaver_glue.cpp - Glue Kheperix CPU to SheepShaver CPU engine interface
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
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

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "xlowmem.h"
#include "core_hooks.h"
#include "strict_mode.h"
#include "emul_op.h"
#include "rom_patches.h"
#include "macos_util.h"
#include "block-alloc.hpp"
#include "sigsegv.h"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-operations.hpp"
#include "cpu/ppc/ppc-instructions.hpp"
#include "thunks.h"
#if PPC_A64_JIT
#include "cpu/jit/aarch64/ppc-jit.h"
#endif

// Used for NativeOp trampolines
#include "video.h"
#include "name_registry.h"
#include "serial.h"
#include "ether.h"
#include "timer.h"

#include <stdio.h>
#include <stdlib.h>
#ifdef HAVE_MALLOC_H
#include <malloc.h>
#endif
#include <fenv.h>
#if PPC_A64_JIT
#include <sys/mman.h>
#include <unistd.h>
#include <math.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#elif !defined(_WIN32)
#include <sys/mman.h>
#include <unistd.h>
#endif

#ifdef USE_SDL_VIDEO
#include "my_sdl.h"
#endif

#if ENABLE_MON
#include "mon.h"
#include "mon_disass.h"
#endif

#define DEBUG 0
#include "debug.h"

extern "C" {
#include "dis-asm.h"
}

// Emulation time statistics
#ifndef EMUL_TIME_STATS
#define EMUL_TIME_STATS 0
#endif

#if EMUL_TIME_STATS
static clock_t emul_start_time;
static uint32 interrupt_count = 0, ppc_interrupt_count = 0;
static clock_t interrupt_time = 0;
static uint32 exec68k_count = 0;
static clock_t exec68k_time = 0;
static uint32 native_exec_count = 0;
static clock_t native_exec_time = 0;
static uint32 macos_exec_count = 0;
static clock_t macos_exec_time = 0;
#endif

static void enter_mon(void)
{
	// Start up mon in real-mode
#if ENABLE_MON
	const char *arg[4] = {"mon", "-m", "-r", NULL};
	mon(3, arg);
#endif
}

// From rsrc_patches.cpp
extern "C" void check_load_invoc(uint32 type, int16 id, uint32 h);
extern "C" void named_check_load_invoc(uint32 type, uint32 name, uint32 h);

// PowerPC EmulOp to exit from emulation loop
const uint32 POWERPC_EXEC_RETURN = POWERPC_EMUL_OP | 1;

// Enable Execute68k() safety checks?
#define SAFE_EXEC_68K 1

// Save FP state in Execute68k()?
#define SAVE_FP_EXEC_68K 1

// Interrupts in EMUL_OP mode?
#define INTERRUPTS_IN_EMUL_OP_MODE 1

// Interrupts in native mode?
#define INTERRUPTS_IN_NATIVE_MODE 1

// Pointer to Kernel Data
static KernelData * kernel_data;

// SIGSEGV handler
sigsegv_return_t sigsegv_handler(sigsegv_address_t, sigsegv_address_t);

#if PPC_ENABLE_JIT && PPC_REENTRANT_JIT
// Special trampolines for EmulOp and NativeOp
static uint8 *emul_op_trampoline;
static uint8 *native_op_trampoline;
#endif


/**
 *		PowerPC emulator glue with special 'sheep' opcodes
 **/

enum {
	PPC_I(SHEEP) = PPC_I(MAX),
	PPC_I(SHEEP_MAX)
};

class sheepshaver_cpu
	: public powerpc_cpu
{
	void init_decoder();
	void execute_sheep(uint32 opcode);

public:

	// Constructor
	sheepshaver_cpu();

	// CR & XER accessors
	uint32 get_cr() const		{ return cr().get(); }
	void set_cr(uint32 v)		{ cr().set(v); }
	uint32 get_xer() const		{ return xer().get(); }
	void set_xer(uint32 v)		{ xer().set(v); }
	void get_registers(uint32 r[5]) const { r[0] = pc(); r[1] = lr(); r[2] = ctr(); r[3] = gpr(1); r[4] = gpr(2); }

	// Execute NATIVE_OP routine
	void execute_native_op(uint32 native_op);
	static void call_execute_native_op(powerpc_cpu * cpu, uint32 native_op);

	// Execute EMUL_OP routine
	void execute_emul_op(uint32 emul_op);
	static void call_execute_emul_op(powerpc_cpu * cpu, uint32 emul_op);

	// Execute 68k routine
	void execute_68k(uint32 entry, M68kRegisters *r);

	// Execute ppc routine
	void execute_ppc(uint32 entry);

	// Execute MacOS/PPC code
	uint32 execute_macos_code(uint32 tvect, int nargs, uint32 const *args);

#if PPC_ENABLE_JIT
	// Compile one instruction
	virtual int compile1(codegen_context_t & cg_context);
#endif
	// Resource manager thunk
	void get_resource(uint32 old_get_resource);
	static void call_get_resource(powerpc_cpu * cpu, uint32 old_get_resource);

	// Handle MacOS interrupt
	void interrupt(uint32 entry);

	// Make sure the SIGSEGV handler can access CPU registers
	friend sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip);
	friend void sigsegv_dump_guest_state(sigsegv_info_t *sip);

#if PPC_A64_JIT
	// For the AArch64 JIT's generated code
	void jit_execute_sheep(uint32 opcode, uint32 at) { pc() = at; execute_sheep(opcode); }
	// An FP instruction the generated code leaves to the interpreter as it
	// runs; pc stays where it was
	void jit_execute_fp(uint32 opcode) { const uint32 at = pc(); decode_entry(opcode)->execute(this, opcode); pc() = at; }

	// SS_JIT_SELFTEST: check that stores over compiled code reach the JIT
	int jit_self_test();
#endif

	// SS_ALTIVEC_SELFTEST: check AltiVec operations whose destination is
	// also a source
	int altivec_self_test();

	// SS_ISA_TEST: the instruction tests (isa_test.inc) set and read the
	// registers directly
	friend struct isa_tester;

	// SS_ISA_TEST=illegal, trap: run one such instruction (tests/fault)
	int fault_self_test(const char *what);
	// SS_ISA_TEST=lowmem: loads and stores in the guest's low memory
	int lowmem_self_test(void);

	// The message for an illegal instruction, and for an access skipped
	static void illegal_seen(powerpc_cpu *cpu, uint32 opcode);
	static void watch_illegal() { illegal_observer = illegal_seen; }
	void bad_access_seen(uint32 pc, uintptr addr);
};

sheepshaver_cpu::sheepshaver_cpu()
{
	init_decoder();

#if PPC_A64_JIT
	ppc_jit_a64_enabled = PrefsFindBool("jit") && ppc_jit_aarch64_init(65536);
	ppc_jit_aarch64_recovered = FaultRecovered;
#endif

#if PPC_ENABLE_JIT
	if (PrefsFindBool("jit"))
		enable_jit();
#endif
}

void sheepshaver_cpu::init_decoder()
{
	static const instr_info_t sheep_ii_table[] = {
		{ "sheep",
		  (execute_pmf)&sheepshaver_cpu::execute_sheep,
		  PPC_I(SHEEP),
		  D_form, 6, 0, CFLOW_JUMP | CFLOW_TRAP
		}
	};

	const int ii_count = sizeof(sheep_ii_table)/sizeof(sheep_ii_table[0]);
	D(bug("SheepShaver extra decode table has %d entries\n", ii_count));

	for (int i = 0; i < ii_count; i++) {
		const instr_info_t * ii = &sheep_ii_table[i];
		init_decoder_entry(ii);
	}
}

/*		NativeOp instruction format:
		+------------+-------------------------+--+-----------+------------+
		|      6     |                         |FN|    OP     |      2     |
		+------------+-------------------------+--+-----------+------------+
		 0         5 |6                      18 19 20      25 26        31
*/

typedef bit_field< 19, 19 > FN_field;
typedef bit_field< 20, 25 > NATIVE_OP_field;
typedef bit_field< 26, 31 > EMUL_OP_field;

void sheepshaver_cpu::call_execute_emul_op(powerpc_cpu * cpu, uint32 emul_op) {
	static_cast<sheepshaver_cpu *>(cpu)->execute_emul_op(emul_op);
}

// Execute EMUL_OP routine
void sheepshaver_cpu::execute_emul_op(uint32 emul_op)
{
	// Host code: the guest's FP status goes into the FPSCR first, and the
	// host's own FP flags are dropped afterwards (also in execute_native_op)
	fpscr_sync();
	M68kRegisters r68;
	WriteMacInt32(XLM_68K_R25, gpr(25));
	WriteMacInt32(XLM_RUN_MODE, MODE_EMUL_OP);
	for (int i = 0; i < 8; i++)
		r68.d[i] = gpr(8 + i);
	for (int i = 0; i < 7; i++)
		r68.a[i] = gpr(16 + i);
	r68.a[7] = gpr(1);
	uint32 saved_cr = get_cr() & 0xff9fffff; // mask_operand::compute(11, 8)
	uint32 saved_xer = get_xer();
	EmulOp(&r68, gpr(24), emul_op);
	set_cr(saved_cr);
	set_xer(saved_xer);
	for (int i = 0; i < 8; i++)
		gpr(8 + i) = r68.d[i];
	for (int i = 0; i < 7; i++)
		gpr(16 + i) = r68.a[i];
	gpr(1) = r68.a[7];
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);
	fpscr_discard();
}

// Execute SheepShaver instruction
void sheepshaver_cpu::execute_sheep(uint32 opcode)
{
//	D(bug("Extended opcode %08x at %08x (68k pc %08x)\n", opcode, pc(), gpr(24)));
	assert((((opcode >> 26) & 0x3f) == 6) && OP_MAX <= 64 + 3);

	switch (opcode & 0x3f) {
	case 0:		// EMUL_RETURN
		QuitEmulator();
		break;

	case 1:		// EXEC_RETURN
		spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
		break;

	case 2:		// EXEC_NATIVE
		if (NATIVE_OP_field::extract(opcode) == NATIVE_PK_CALL) {
			// NewWorld pseudo-kernel trap: the handler sets pc itself, and
			// may switch contexts (see pk_syscall)
			fpscr_sync();
			core_hooks::newworld->trap(registers());
			fpscr_discard();
			host_round_from_fpscr();
			fp_enables_written();
			break;
		}
		execute_native_op(NATIVE_OP_field::extract(opcode));
		if (FN_field::test(opcode))
			pc() = lr();
		else
			pc() += 4;
		break;

	default:	// EMUL_OP
		execute_emul_op(EMUL_OP_field::extract(opcode) - 3);
		pc() += 4;
		break;
	}
}

// Compile one instruction
#if PPC_ENABLE_JIT
// The QuickDraw hooks return bool, and compiled code takes the whole
// register the result comes in: called as they are, through a cast to a
// function that returns uint32, they left what the compiler had above the
// low byte in r3, and QuickDraw took a refused operation for an accepted
// one. (x86-64 GCC returns bool in al only.)
static uint32 nqd_sync_hook_r3(uint32 p) { return NQD_sync_hook(p); }
static uint32 nqd_bitblt_hook_r3(uint32 p) { return NQD_bitblt_hook(p); }
static uint32 nqd_fillrect_hook_r3(uint32 p) { return NQD_fillrect_hook(p); }
static uint32 nqd_unknown_hook_r3(uint32 p) { return NQD_unknown_hook(p); }

int sheepshaver_cpu::compile1(codegen_context_t & cg_context)
{
	const instr_info_t *ii = cg_context.instr_info;
	if (ii->mnemo != PPC_I(SHEEP))
		return COMPILE_FAILURE;

	int status = COMPILE_FAILURE;
	powerpc_dyngen & dg = cg_context.codegen;
	uint32 opcode = cg_context.opcode;

	switch (opcode & 0x3f) {
	case 0:		// EMUL_RETURN
		dg.gen_invoke(QuitEmulator);
		status = COMPILE_CODE_OK;
		break;

	case 1:		// EXEC_RETURN
		dg.gen_spcflags_set(SPCFLAG_CPU_EXEC_RETURN);
		// Don't check for pending interrupts, we do know we have to
		// get out of this block ASAP
		dg.gen_exec_return();
		status = COMPILE_EPILOGUE_OK;
		break;

	case 2: {	// EXEC_NATIVE
		uint32 selector = NATIVE_OP_field::extract(opcode);
		// NewWorld pseudo-kernel trap: left to execute_sheep(), which
		// hands it to the pseudo-kernel; that sets pc itself
		if (selector == NATIVE_PK_CALL)
			break;
		switch (selector) {
#if !PPC_REENTRANT_JIT
		// Filter out functions that may invoke Execute68k() or
		// CallMacOS(), this would break reentrancy as they could
		// invalidate the translation cache and even overwrite
		// continuation code when we are done with them.
		case NATIVE_PATCH_NAME_REGISTRY:
			dg.gen_invoke(DoPatchNameRegistry);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_VIDEO_INSTALL_ACCEL:
			dg.gen_invoke(VideoInstallAccel);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_VIDEO_VBL:
			dg.gen_invoke(VideoVBL);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_GET_RESOURCE:
		case NATIVE_GET_1_RESOURCE:
		case NATIVE_GET_IND_RESOURCE:
		case NATIVE_GET_1_IND_RESOURCE:
		case NATIVE_R_GET_RESOURCE: {
			static const uint32 get_resource_ptr[] = {
				XLM_GET_RESOURCE,
				XLM_GET_1_RESOURCE,
				XLM_GET_IND_RESOURCE,
				XLM_GET_1_IND_RESOURCE,
				XLM_R_GET_RESOURCE
			};
			uint32 old_get_resource = ReadMacInt32(get_resource_ptr[selector - NATIVE_GET_RESOURCE]);
			typedef void (*func_t)(dyngen_cpu_base, uint32);
			func_t func = &sheepshaver_cpu::call_get_resource;
			dg.gen_invoke_CPU_im(func, old_get_resource);
			status = COMPILE_CODE_OK;
			break;
		}
#endif
		case NATIVE_CHECK_LOAD_INVOC:
			dg.gen_load_T0_GPR(3);
			dg.gen_load_T1_GPR(4);
			dg.gen_se_16_32_T1();
			dg.gen_load_T2_GPR(5);
			dg.gen_invoke_T0_T1_T2((void (*)(uint32, uint32, uint32))check_load_invoc);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NAMED_CHECK_LOAD_INVOC:
			dg.gen_load_T0_GPR(3);
			dg.gen_load_T1_GPR(4);
			dg.gen_load_T2_GPR(5);
			dg.gen_invoke_T0_T1_T2((void (*)(uint32, uint32, uint32))named_check_load_invoc);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_SYNC_HOOK:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0_ret_T0(nqd_sync_hook_r3);
			dg.gen_store_T0_GPR(3);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_BITBLT_HOOK:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0_ret_T0(nqd_bitblt_hook_r3);
			dg.gen_store_T0_GPR(3);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_FILLRECT_HOOK:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0_ret_T0(nqd_fillrect_hook_r3);
			dg.gen_store_T0_GPR(3);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_UNKNOWN_HOOK:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0_ret_T0(nqd_unknown_hook_r3);
			dg.gen_store_T0_GPR(3);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_BITBLT:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0((void (*)(uint32))NQD_bitblt);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_INVRECT:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0((void (*)(uint32))NQD_invrect);
			status = COMPILE_CODE_OK;
			break;
		case NATIVE_NQD_FILLRECT:
			dg.gen_load_T0_GPR(3);
			dg.gen_invoke_T0((void (*)(uint32))NQD_fillrect);
			status = COMPILE_CODE_OK;
			break;
		}
		// Could we fully translate this NativeOp?
		if (status == COMPILE_CODE_OK) {
			if (!FN_field::test(opcode))
				cg_context.done_compile = false;
			else {
				dg.gen_load_T0_LR_aligned();
				dg.gen_set_PC_T0();
				cg_context.done_compile = true;
			}
			break;
		}
#if PPC_REENTRANT_JIT
		// Try to execute NativeOp trampoline
		if (!FN_field::test(opcode))
			dg.gen_set_PC_im(cg_context.pc + 4);
		else {
			dg.gen_load_T0_LR_aligned();
			dg.gen_set_PC_T0();
		}
		dg.gen_mov_32_T0_im(selector);
		dg.gen_jmp(native_op_trampoline);
		cg_context.done_compile = true;
		status = COMPILE_EPILOGUE_OK;
		break;
#else
		// Invoke NativeOp handler
		if (!FN_field::test(opcode)) {
			typedef void (*func_t)(dyngen_cpu_base, uint32);
			func_t func = &sheepshaver_cpu::call_execute_native_op;
			dg.gen_invoke_CPU_im(func, selector);
			cg_context.done_compile = false;
			status = COMPILE_CODE_OK;
		}
		// Otherwise, let it generate a call to execute_sheep() which
		// will cause necessary updates to the program counter
		break;
#endif
	}

	default: {	// EMUL_OP
		uint32 emul_op = EMUL_OP_field::extract(opcode) - 3;
#if PPC_REENTRANT_JIT
		// Try to execute EmulOp trampoline
		dg.gen_set_PC_im(cg_context.pc + 4);
		dg.gen_mov_32_T0_im(emul_op);
		dg.gen_jmp(emul_op_trampoline);
		cg_context.done_compile = true;
		status = COMPILE_EPILOGUE_OK;
		break;
#else
		// Invoke EmulOp handler
		typedef void (*func_t)(dyngen_cpu_base, uint32);
		func_t func = &sheepshaver_cpu::call_execute_emul_op;
		dg.gen_invoke_CPU_im(func, emul_op);
		cg_context.done_compile = false;
		status = COMPILE_CODE_OK;
		break;
#endif
	}
	}
	return status;
}
#endif

// Handle MacOS interrupt
void sheepshaver_cpu::interrupt(uint32 entry)
{
#if EMUL_TIME_STATS
	ppc_interrupt_count++;
	const clock_t interrupt_start = clock();
#endif

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();
	uint32 saved_sp = gpr(1);

	// Initialize stack pointer to SheepShaver alternate stack base
	gpr(1) = SignalStackBase() - 64;

	// Build trampoline to return from interrupt
	SheepVar32 trampoline = POWERPC_EXEC_RETURN;

	// Prepare registers for nanokernel interrupt routine
	WriteMacInt32(KERNEL_DATA_BASE + 0x004, gpr(1));
	WriteMacInt32(KERNEL_DATA_BASE + 0x018, gpr(6));

	gpr(6) = ReadMacInt32(KERNEL_DATA_BASE + 0x65c);
	assert(gpr(6) != 0);
	WriteMacInt32(gpr(6) + 0x13c, gpr(7));
	WriteMacInt32(gpr(6) + 0x144, gpr(8));
	WriteMacInt32(gpr(6) + 0x14c, gpr(9));
	WriteMacInt32(gpr(6) + 0x154, gpr(10));
	WriteMacInt32(gpr(6) + 0x15c, gpr(11));
	WriteMacInt32(gpr(6) + 0x164, gpr(12));
	WriteMacInt32(gpr(6) + 0x16c, gpr(13));

	gpr(1)  = KernelDataAddr;
	gpr(7)  = ReadMacInt32(KERNEL_DATA_BASE + 0x660);
	gpr(8)  = 0;
	gpr(10) = trampoline.addr();
	gpr(12) = trampoline.addr();
	gpr(13) = get_cr();

	// rlwimi. r7,r7,8,0,0
	uint32 result = op_ppc_rlwimi::apply(gpr(7), 8, 0x80000000, gpr(7));
	record_cr0(result);
	gpr(7) = result;

	gpr(11) = 0xf072; // MSR (SRR1)
	cr().set((gpr(11) & 0x0fff0000) | (get_cr() & ~0x0fff0000));

	// Enter nanokernel
	execute(entry);

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;
	gpr(1) = saved_sp;

#if EMUL_TIME_STATS
	interrupt_time += (clock() - interrupt_start);
#endif
}

// Execute 68k routine
void sheepshaver_cpu::execute_68k(uint32 entry, M68kRegisters *r)
{
#if EMUL_TIME_STATS
	exec68k_count++;
	const clock_t exec68k_start = clock();
#endif

#if SAFE_EXEC_68K
	if (ReadMacInt32(XLM_RUN_MODE) != MODE_EMUL_OP)
		printf("FATAL: Execute68k() not called from EMUL_OP mode\n");
#endif

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();
	uint32 saved_cr = get_cr();

	// Create MacOS stack frame
	// FIXME: make sure MacOS doesn't expect PPC registers to live on top
	uint32 sp = gpr(1);
	gpr(1) -= 56;
	WriteMacInt32(gpr(1), sp);

	// Save PowerPC registers
	uint32 saved_GPRs[19];
	memcpy(&saved_GPRs[0], &gpr(13), sizeof(uint32)*(32-13));
#if SAVE_FP_EXEC_68K
	double saved_FPRs[18];
	memcpy(&saved_FPRs[0], &fpr(14), sizeof(double)*(32-14));
#endif

	// Setup registers for 68k emulator
	cr().set(CR_SO_field<2>::mask());			// Supervisor mode
	for (int i = 0; i < 8; i++)					// d[0]..d[7]
	  gpr(8 + i) = r->d[i];
	for (int i = 0; i < 7; i++)					// a[0]..a[6]
	  gpr(16 + i) = r->a[i];
	gpr(23) = 0;
	gpr(24) = entry;
	gpr(25) = ReadMacInt32(XLM_68K_R25);		// MSB of SR
	gpr(26) = 0;
	gpr(28) = 0;								// VBR
	gpr(29) = ReadMacInt32(KERNEL_DATA_BASE + 0x1074);		// Pointer to opcode table
	gpr(30) = ReadMacInt32(KERNEL_DATA_BASE + 0x1078);		// Address of emulator
	gpr(31) = KernelDataAddr + 0x1000;

	// Push return address (points to EXEC_RETURN opcode) on stack
	gpr(1) -= 4;
	WriteMacInt32(gpr(1), XLM_EXEC_RETURN_OPCODE);
	
	// Rentering 68k emulator
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);

	// Set r0 to 0 for 68k emulator
	gpr(0) = 0;

	// Execute 68k opcode
	uint32 opcode = ReadMacInt16(gpr(24));
	gpr(27) = (int32)(int16)ReadMacInt16(gpr(24) += 2);
	gpr(29) += opcode * 8;
	execute(gpr(29));

	// Save r25 (contains current 68k interrupt level)
	WriteMacInt32(XLM_68K_R25, gpr(25));

	// Reentering EMUL_OP mode
	WriteMacInt32(XLM_RUN_MODE, MODE_EMUL_OP);

	// Save 68k registers
	for (int i = 0; i < 8; i++)					// d[0]..d[7]
	  r->d[i] = gpr(8 + i);
	for (int i = 0; i < 7; i++)					// a[0]..a[6]
	  r->a[i] = gpr(16 + i);

	// Restore PowerPC registers
	memcpy(&gpr(13), &saved_GPRs[0], sizeof(uint32)*(32-13));
#if SAVE_FP_EXEC_68K
	memcpy(&fpr(14), &saved_FPRs[0], sizeof(double)*(32-14));
#endif

	// Cleanup stack
	gpr(1) += 56;

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;
	set_cr(saved_cr);

#if EMUL_TIME_STATS
	exec68k_time += (clock() - exec68k_start);
#endif
}

// Call MacOS PPC code
uint32 sheepshaver_cpu::execute_macos_code(uint32 tvect, int nargs, uint32 const *args)
{
#if EMUL_TIME_STATS
	macos_exec_count++;
	const clock_t macos_exec_start = clock();
#endif

	// Save program counters and branch registers
	uint32 saved_pc = pc();
	uint32 saved_lr = lr();
	uint32 saved_ctr= ctr();

	// Build trampoline with EXEC_RETURN
	SheepVar32 trampoline = POWERPC_EXEC_RETURN;
	lr() = trampoline.addr();

	gpr(1) -= 64;								// Create stack frame
	uint32 proc = ReadMacInt32(tvect);			// Get routine address
	uint32 toc = ReadMacInt32(tvect + 4);		// Get TOC pointer

	// Save PowerPC registers (r2 and up to eight arguments)
	uint32 regs[9];
	regs[0] = gpr(2);
	for (int i = 0; i < nargs; i++)
		regs[i + 1] = gpr(i + 3);

	// Prepare and call MacOS routine
	gpr(2) = toc;
	for (int i = 0; i < nargs; i++)
		gpr(i + 3) = args[i];
	execute(proc);
	uint32 retval = gpr(3);

	// Restore PowerPC registers
	for (int i = 0; i <= nargs; i++)
		gpr(i + 2) = regs[i];

	// Cleanup stack
	gpr(1) += 64;

	// Restore program counters and branch registers
	pc() = saved_pc;
	lr() = saved_lr;
	ctr()= saved_ctr;

#if EMUL_TIME_STATS
	macos_exec_time += (clock() - macos_exec_start);
#endif

	return retval;
}

// Execute ppc routine
inline void sheepshaver_cpu::execute_ppc(uint32 entry)
{
	// Save branch registers
	uint32 saved_lr = lr();

	SheepVar32 trampoline = POWERPC_EXEC_RETURN;
	WriteMacInt32(trampoline.addr(), POWERPC_EXEC_RETURN);
	lr() = trampoline.addr();

	execute(entry);

	// Restore branch registers
	lr() = saved_lr;
}

void sheepshaver_cpu::call_get_resource(powerpc_cpu * cpu, uint32 old_get_resource) {
	static_cast<sheepshaver_cpu *>(cpu)->get_resource(old_get_resource);
}

// Resource Manager thunk
inline void sheepshaver_cpu::get_resource(uint32 old_get_resource)
{
	uint32 type = gpr(3);
	int16 id = gpr(4);

	// Create stack frame
	gpr(1) -= 56;

	// Call old routine
	execute_ppc(old_get_resource);

	// Call CheckLoad()
	uint32 handle = gpr(3);
	check_load_invoc(type, id, handle);
	gpr(3) = handle;

	// Cleanup stack
	gpr(1) += 56;
}


/**
 *		SheepShaver CPU engine interface
 **/

// PowerPC CPU emulator
static sheepshaver_cpu *ppc_cpu = NULL;

void FlushCodeCache(uintptr start, uintptr end)
{
	D(bug("FlushCodeCache(%08x, %08x)\n", start, end));
	ppc_cpu->invalidate_cache_range(start, end);
}

// pc, lr, ctr, r1 and r2, read while the CPU runs: a sample for testctl,
// not a consistent snapshot. Under the JIT, pc is where the block began.
void GetGuestRegisters(uint32 r[5])
{
	if (ppc_cpu == NULL) {
		r[0] = r[1] = r[2] = r[3] = r[4] = 0;
		return;
	}
	ppc_cpu->get_registers(r);
}

// The guest's time base counts from when the emulator started, as a real
// machine's counts from power-on. Counting from the host's boot (macOS) or
// from 1970 (Linux) gave the guest an UpTime() of weeks or decades, and a
// program that keeps uptime as int milliseconds (Quake III) finds its clock
// stopped once that passes 24.8 days.
static uint64 timebase_start_usec = 0;

uint64 GuestUptime_usec(void)
{
	return GetTicks_usec() - timebase_start_usec;
}

uint64 GuestTimebase(void)
{
	const uint64 usec = GuestUptime_usec();
	const uint64 freq = (uint32)TimebaseSpeed;
	return usec / 1000000 * freq + usec % 1000000 * freq / 1000000;
}

#if PPC_A64_JIT
/*
 *  Helpers called by the code the AArch64 JIT generates
 *  (src/cpu/jit/aarch64/ppc-jit.cpp). From rcarmo/macemu-jit at ba4a541f,
 *  by Rui Carmo.
 *  Changed here: SheepShaver opcodes go through execute_sheep() as in the
 *  interpreter; icbi goes through the CPU, which gathers a run of lines
 *  as the interpreter does, and flushes the decode cache too; guest pages are probed at their host address; stores over
 *  compiled code drop it.
 */

extern "C" void sheepshaver_jit_execute_sheep(void *regs, uint32 opcode, uint32 pc)
{
	(void)regs;
	ppc_cpu->jit_execute_sheep(opcode, pc);
}

// icbi: the line joins the pending lines, as in the interpreter, and isync
// invalidates them. A guest that flushes a run of lines then drops its
// compiled blocks once, not once a line.
extern "C" void sheepshaver_jit_icbi(uint32 ea)
{
	ppc_cpu->add_icbi_line(ea);
}

// isync: where the compiled code finds the icbi lines left pending, and
// the flush it calls when there are some
extern "C" const void *sheepshaver_jit_pending_icbi(void)
{
	return ppc_cpu->pending_icbi_range();
}

extern "C" void sheepshaver_jit_isync(void)
{
	ppc_cpu->flush_pending_icbi_range();
}

// The reserved area that holds the frame buffers, in guest addresses: one
// range, mapped read and write for the emulator's life, wherever in it
// screen_base is. False if there is none.
extern void *vm_reserved_area(size_t *size);
extern "C" bool sheepshaver_jit_reserved_range(uint32 *start, uint32 *size)
{
	size_t bytes;
	void *area = vm_reserved_area(&bytes);
	if (area == NULL || bytes == 0)
		return false;
	uint64 s = Host2MacAddr((uint8 *)area);
	if (s + bytes > 0x100000000ULL)
		return false;
	*start = (uint32)s;
	*size = (uint32)bytes;
	return true;
}

// mftb, as get_tb_ticks() in ppc-execute.cpp
extern "C" uint64 sheepshaver_jit_get_tb_ticks(void)
{
	return GuestTimebase();
}

// A store went to [ea, ea + size): if compiled code was there, drop it,
// as an icbi would (see ppc_jit_code_lines)
static inline void sheepshaver_jit_note_store(uint32 ea, uint32 size)
{
	if (ppc_jit_aarch64_store_in_code_lines(ea, size) && ppc_jit_aarch64_store_hits_code(ea, size))
		ppc_cpu->invalidate_cache_range(ea, ea + size);
}

extern "C" void sheepshaver_jit_dcbz(uint32 ea)
{
	Mac_memset(ea & ~31U, 0, 32);
	sheepshaver_jit_note_store(ea & ~31U, 32);
}

static inline bool sheepshaver_jit_range_contains(uint32 ea, uint32 size, uint32 start, uint64 bytes)
{
	if (size == 0)
		return false;
	uint64 a = ea;
	uint64 s = start;
	return a >= s && a + size <= s + bytes;
}

// The helpers below make the loads and stores that compiled code does not
// make in line: those outside the areas it tests for. Each makes the access
// as the interpreter does. Where the guest has no memory the access faults,
// and the memory fault's handler does what it does for the interpreter:
// it reports the access and steps over it (a load then gives 0), or stops
// (strict mode, ignoresegv false). Until 2026-12-24 the helpers asked the
// host first whether the page was mapped (mincore) and left the access out
// if not, with nothing said; Linux answers that question, macOS does not,
// so the two hosts differed. The old_value arguments are from then, and
// are kept so that the compiled code stays the same.
extern "C" uint32 sheepshaver_jit_safe_lwz(uint32 ea, uint32 /* old_value */)
{
	return ReadMacInt32(ea);
}

static inline bool sheepshaver_jit_overlaps_zero_page(uint32 ea, uint32 size)
{
	uint32 zp = SheepMem::ZeroPage();
	uint32 ze = zp + SheepMem::PageSize();
	if (size == 0 || ea + size < ea)
		return true; /* wrap/invalid: never write */
	return ea < ze && ea + size > zp;
}

extern "C" void sheepshaver_jit_safe_stw(uint32 ea, uint32 value)
{
	if (sheepshaver_jit_overlaps_zero_page(ea, 4))
		return;
	WriteMacInt32(ea, value);
	sheepshaver_jit_note_store(ea, 4);
}

// load_kind/store_kind: 1 = byte, 2 = half (zero-extended), 3 = half
// (sign-extended), 4 = word
extern "C" uint32 sheepshaver_jit_safe_load(uint32 ea, uint32 /* old_value */, uint32 load_kind)
{
	switch (load_kind) {
	case 1: return ReadMacInt8(ea);
	case 2: return ReadMacInt16(ea);
	case 3: return (uint32)(int32)(int16)ReadMacInt16(ea);
	default: return ReadMacInt32(ea);
	}
}

extern "C" void sheepshaver_jit_safe_store(uint32 ea, uint32 value, uint32 store_kind)
{
	uint32 size = (store_kind == 1) ? 1 : (store_kind == 2 ? 2 : 4);
	if (sheepshaver_jit_overlaps_zero_page(ea, size))
		return;
	switch (store_kind) {
	case 1: WriteMacInt8(ea, value); break;
	case 2: WriteMacInt16(ea, value); break;
	default: WriteMacInt32(ea, value); break;
	}
	sheepshaver_jit_note_store(ea, size);
}

extern "C" uint32 sheepshaver_jit_safe_load_reversed(uint32 ea, uint32 old_value, uint32 access_size)
{
	if (access_size != 2 && access_size != 4)
		return old_value;
	return access_size == 2 ? vm_read_memory_2_reversed(ea) : vm_read_memory_4_reversed(ea);
}

extern "C" void sheepshaver_jit_safe_store_reversed(uint32 ea, uint32 value, uint32 access_size)
{
	if (access_size != 2 && access_size != 4)
		return;
	if (sheepshaver_jit_overlaps_zero_page(ea, access_size))
		return;
	if (access_size == 2)
		vm_write_memory_2_reversed(ea, value);
	else
		vm_write_memory_4_reversed(ea, value);
	sheepshaver_jit_note_store(ea, access_size);
}

// By bits, as the interpreter's fp_load_single_convert (ppc-execute.hpp):
// a signalling NaN stays signalling, where the host's conversion quiets it
static uint64 sheepshaver_jit_fp_load_single_convert(uint32 v)
{
	const uint64 sign = (uint64)(v & 0x80000000) << 32;
	const uint32 exp = (v >> 23) & 0xff;
	const uint32 frac = v & 0x007fffff;
	if (exp == 0) {
		if (frac == 0)
			return sign;
		const int shift = __builtin_clz(frac) - 8;
		return sign | ((uint64)(1023 - 126 - shift) << 52) |
			((uint64)((frac << shift) & 0x007fffff) << 29);
	}
	if (exp == 0xff)
		return sign | UVAL64(0x7ff0000000000000) | ((uint64)frac << 29);
	return sign | ((uint64)(exp + 1023 - 127) << 52) | ((uint64)frac << 29);
}

// Host FP code of the glue's own keeps the flags it raises out of the
// FPSCR, as the interpreter's fp_host_flags_guard does (ppc-execute.cpp):
// the guest's compiled FP operations leave theirs for fpscr_sync(), and
// those raised before stay
struct sheepshaver_jit_flags_guard {
	int before;
	sheepshaver_jit_flags_guard() : before(host_fetestexcept(FE_ALL_EXCEPT)) { }
	void take() {
		febarrier();
		const int raised = host_fetestexcept(FE_ALL_EXCEPT) & ~before;
		if (raised)
			host_feclearexcept(raised);
	}
};

// stfs: converting a double that is denormal in single raises the host's
// underflow and inexact flags, which are no FPSCR bits (section 8.2, stfs)
static uint32 sheepshaver_jit_fp_store_single_convert(uint64 v)
{
	int exp = (v >> 52) & 0x7ff;
	if (exp < 874 || exp > 896)
		return (uint32)(((v >> 32) & 0xc0000000) | ((v >> 29) & 0x3fffffff));
	sheepshaver_jit_flags_guard g;
	union { uint32 i; float f; double d; uint64 j; } x;
	x.j = v;
	volatile double in = x.d;
	volatile float out = (float)in;
	x.f = out;
	g.take();
	return x.i;
}

extern "C" void sheepshaver_jit_fp_load(powerpc_registers *r, uint32 ea, uint32 fpr, uint32 is_double)
{
	if (!r || fpr >= 32)
		return;
	r->fpr[fpr].j = is_double ? vm_read_memory_8(ea) : sheepshaver_jit_fp_load_single_convert(vm_read_memory_4(ea));
}

extern "C" void sheepshaver_jit_fp_store(powerpc_registers *r, uint32 ea, uint32 fpr, uint32 is_double)
{
	if (!r || fpr >= 32)
		return;
	uint32 size = is_double ? 8 : 4;
	if (sheepshaver_jit_overlaps_zero_page(ea, size))
		return;
	if (is_double)
		vm_write_memory_8(ea, r->fpr[fpr].j);
	else
		vm_write_memory_4(ea, sheepshaver_jit_fp_store_single_convert(r->fpr[fpr].j));
	sheepshaver_jit_note_store(ea, size);
}

#if PPC_ENABLE_FPU_EXCEPTIONS
#error "the AArch64 JIT's floating point does not take FPU exceptions"
#endif

// The FPSCR status bits with the AArch64 JIT are kept as the interpreter
// keeps them (ppc-execute.cpp, fpscr_sync): the compiled FP operations
// leave the host's flags raised and write their record into fp_last, and
// whatever reads the FPSCR brings it up to date from both. Those cases the
// compiled code does not handle in line (a NaN, infinity, zero or denormal
// among the operands or the result, a single-precision result that would
// round twice, an unordered compare, a conversion out of range) come here,
// to the interpreter's own instruction, as do mffs and mtfsf.
extern "C" void sheepshaver_jit_fp_interp(powerpc_registers *r, uint32 opcode)
{
	(void)r;
	ppc_cpu->jit_execute_fp(opcode);
}

// Where the compiled FP operations write their record, from the registers
extern "C" ptrdiff_t sheepshaver_jit_fp_last_offset(void)
{
	return ppc_cpu ? ppc_cpu->fp_last_offset() : -1;
}

// lvx and stvx where the JIT does not reach memory inline. ea is aligned
// to 16, so the access lies in one page.
extern "C" void sheepshaver_jit_vec_load(powerpc_registers *r, uint32 ea, uint32 vr)
{
	if (!r || vr >= 32)
		return;
	for (int i = 0; i < 4; i++)
		r->vr[vr].w[i] = vm_read_memory_4(ea + 4 * i);
}

extern "C" void sheepshaver_jit_vec_store(powerpc_registers *r, uint32 ea, uint32 vr)
{
	if (!r || vr >= 32)
		return;
	if (sheepshaver_jit_overlaps_zero_page(ea, 16))
		return;
	for (int i = 0; i < 4; i++)
		vm_write_memory_4(ea + 4 * i, r->vr[vr].w[i]);
	sheepshaver_jit_note_store(ea, 16);
}

// lvebx, lvehx and lvewx, and stvebx, stvehx and stvewx, likewise: one
// element of size bytes, ea aligned to it. The element is the one at ea's
// offset within its 16 bytes; a VR is four host-endian words (this host is
// little-endian), so byte element e is b[e ^ 3] and halfword e is h[e ^ 1],
// as the interpreter's mixed-endian operands have them.
extern "C" void sheepshaver_jit_vec_elem_load(powerpc_registers *r, uint32 ea, uint32 vr, uint32 size)
{
	if (!r || vr >= 32)
		return;
	powerpc_vr &v = r->vr[vr];
	if (size == 1)
		v.b[(ea & 15) ^ 3] = vm_read_memory_1(ea);
	else if (size == 2)
		v.h[((ea >> 1) & 7) ^ 1] = vm_read_memory_2(ea);
	else
		v.w[(ea >> 2) & 3] = vm_read_memory_4(ea);
}

extern "C" void sheepshaver_jit_vec_elem_store(powerpc_registers *r, uint32 ea, uint32 vr, uint32 size)
{
	if (!r || vr >= 32)
		return;
	if (sheepshaver_jit_overlaps_zero_page(ea, size))
		return;
	const powerpc_vr &v = r->vr[vr];
	if (size == 1)
		vm_write_memory_1(ea, v.b[(ea & 15) ^ 3]);
	else if (size == 2)
		vm_write_memory_2(ea, v.h[((ea >> 1) & 7) ^ 1]);
	else
		vm_write_memory_4(ea, v.w[(ea >> 2) & 3]);
	sheepshaver_jit_note_store(ea, size);
}

// lmw and stmw save and restore registers on the stack, in RAM nearly
// always. When all the words are in RAM, each is valid, so they are moved
// without asking word by word, and a store is noted once: it covers at
// most 128 bytes, as the code-line check allows.
extern "C" void sheepshaver_jit_lmw(powerpc_registers *r, uint32 ea, uint32 rd)
{
	if (!r || rd >= 32) return;
	if (sheepshaver_jit_range_contains(ea, 4 * (32 - rd), RAMBase, RAMSize)) {
		for (uint32 i = rd; i < 32; i++, ea += 4)
			r->gpr[i] = ReadMacInt32(ea);
		return;
	}
	for (uint32 i = rd; i < 32; i++, ea += 4)
		r->gpr[i] = sheepshaver_jit_safe_lwz(ea, r->gpr[i]);
}

extern "C" void sheepshaver_jit_stmw(powerpc_registers *r, uint32 ea, uint32 rs)
{
	if (!r || rs >= 32) return;
	const uint32 size = 4 * (32 - rs);
	if (sheepshaver_jit_range_contains(ea, size, RAMBase, RAMSize)
	    && !sheepshaver_jit_overlaps_zero_page(ea, size)) {
		for (uint32 i = rs, a = ea; i < 32; i++, a += 4)
			WriteMacInt32(a, r->gpr[i]);
		sheepshaver_jit_note_store(ea, size);
		return;
	}
	for (uint32 i = rs; i < 32; i++, ea += 4)
		sheepshaver_jit_safe_stw(ea, r->gpr[i]);
}

extern "C" void sheepshaver_jit_lswi(powerpc_registers *r, uint32 ea, uint32 rd, uint32 nb)
{
	if (!r || rd >= 32) return;
	if (nb == 0) nb = 32;
	for (uint32 i = 0; i < nb; i++) {
		uint32 reg = (rd + (i >> 2)) & 31;
		uint32 sh = (3 - (i & 3)) * 8;
		uint32 byte = sheepshaver_jit_safe_load(ea + i, 0, 1) & 0xff;
		if ((i & 3) == 0) r->gpr[reg] = byte << 24;
		else r->gpr[reg] = (r->gpr[reg] & ~(0xffu << sh)) | (byte << sh);
	}
}

extern "C" void sheepshaver_jit_stswi(powerpc_registers *r, uint32 ea, uint32 rs, uint32 nb)
{
	if (!r || rs >= 32) return;
	if (nb == 0) nb = 32;
	for (uint32 i = 0; i < nb; i++) {
		uint32 reg = (rs + (i >> 2)) & 31;
		uint32 sh = (3 - (i & 3)) * 8;
		sheepshaver_jit_safe_store(ea + i, (r->gpr[reg] >> sh) & 0xff, 1);
	}
}

// lwarx and stwcx. keep the interpreter's reservation
extern "C" uint32 sheepshaver_jit_lwarx(powerpc_registers *r, uint32 ea)
{
	uint32 v = sheepshaver_jit_safe_lwz(ea, 0);
	r->reserve_valid = 1;
	r->reserve_addr  = ea;
	return v;
}

extern "C" uint32 sheepshaver_jit_stwcx(powerpc_registers *r, uint32 ea, uint32 value)
{
	uint32 ok = 0;
	if (r->reserve_valid) {
		if (r->reserve_addr == ea) {
			sheepshaver_jit_safe_stw(ea, value);
			ok = 1;
		}
		r->reserve_valid = 0;
	}
	return ok;
}
#endif

// Dump PPC registers
static void dump_registers(void)
{
	ppc_cpu->dump_registers();
}

// Dump log
static void dump_log(void)
{
	ppc_cpu->dump_log();
}

static int read_mem(bfd_vma memaddr, bfd_byte *myaddr, int length, struct disassemble_info *info)
{
	Mac2Host_memcpy(myaddr, memaddr, length);
	return 0;
}

// Can the dump below read the guest word at addr? The fault it reports may
// be at a PC with no memory behind it, and reading there would fault again
// in the handler, which ends the process before the report is out.
static bool dump_word_readable(uint32 addr)
{
#if defined(__APPLE__)
	// A copy through the kernel fails, where a load would fault, on a page
	// that is not mapped or not readable
	uint32 w;
	mach_vm_size_t got = 0;
	return mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)(uintptr)Mac2HostAddr(addr), sizeof(w),
	                              (mach_vm_address_t)(uintptr)&w, &got) == KERN_SUCCESS && got == sizeof(w);
#elif defined(_WIN32)
	MEMORY_BASIC_INFORMATION m;
	if (VirtualQuery(Mac2HostAddr(addr), &m, sizeof(m)) == 0 || m.State != MEM_COMMIT)
		return false;
	return !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD));
#else
	// Only whether the page is mapped: a mapped page with no access
	// still faults
	const uintptr psize = (uintptr)getpagesize();
	unsigned char v = 0;
	return mincore((void *)((uintptr)Mac2HostAddr(addr) & ~(psize - 1)), psize, &v) == 0;
#endif
}

static void dump_disassembly(const uint32 pc, const int prefix_count, const int suffix_count)
{
	struct disassemble_info info;
	INIT_DISASSEMBLE_INFO(info, stderr, fprintf);
	info.read_memory_func = read_mem;

	const int count = prefix_count + suffix_count + 1;
	const uint32 base_addr = pc - prefix_count * 4;
	for (int i = 0; i < count; i++) {
		const bfd_vma addr = base_addr + i * 4;
		fprintf(stderr, "%s0x%8llx:  ", addr == pc ? " >" : "  ", addr);
		if (dump_word_readable((uint32)addr))
			print_insn_ppc(addr, &info);
		else
			fprintf(stderr, "unmapped");
		fprintf(stderr, "\n");
	}
}

/*
 *  Where a guest fault happened, for the messages: the area the address
 *  is in, the routine's name when the code carries a traceback table
 *  (compilers for Mac OS put one after each routine, for MacsBug), and
 *  the program that runs. Reads guest memory only where it is mapped.
 */

static bool fault_routine_name(uint32 pc, char *name, size_t size)
{
	// The table follows the routine's last instruction and starts with a
	// zero word. Look for it in the next 16 KB.
	uint32 a = pc & ~3;
	if (!dump_word_readable(a))
		return false;
	for (uint32 n = 0; n < 4096; n++, a += 4) {
		if ((a & 0xfff) == 0 && !dump_word_readable(a))
			return false;
		if (ReadMacInt32(a) != 0)
			continue;
		if (((a + 32) & 0xfff) < 32 && !dump_word_readable(a + 32))
			return false;
		const uint32 t = a + 4;
		const uint8 version = ReadMacInt8(t), flags1 = ReadMacInt8(t + 2), flags2 = ReadMacInt8(t + 3);
		if (version != 0 || !(flags2 & 0x40))
			return false;						// Not a table, or one without a name
		uint32 p = t + 8;
		if (ReadMacInt8(t + 6) || (ReadMacInt8(t + 7) >> 1))
			p += 4;								// The parameters' kinds
		if (flags1 & 0x20) {
			// The routine's length: the table must be that of the routine pc is in
			const uint32 length = ReadMacInt32(p);
			if (length > a || a - length > pc)
				return false;
			p += 4;
		}
		if (flags2 & 0x80)
			p += 4;
		if (flags1 & 0x08)
			p += 4 + 4 * (ReadMacInt32(p) & 0xff);
		uint32 len = ReadMacInt16(p);
		if (len == 0 || len > 255 || len >= size)
			return false;
		for (uint32 i = 0; i < len; i++) {
			const uint8 c = ReadMacInt8(p + 2 + i);
			if (c < 0x21 || c > 0x7e)
				return false;
			name[i] = c;
		}
		name[len] = 0;
		return true;
	}
	return false;
}

// "ROM+12345 (name), program 'Finder'" into buf
static void fault_where(uint32 pc, char *buf, size_t size)
{
	char area[64];
	if (pc >= ROMBase && pc < ROMBase + ROM_AREA_SIZE)
		snprintf(area, sizeof(area), "ROM+%x", pc - ROMBase);
	else if (pc >= DR_CACHE_BASE && pc < DR_CACHE_BASE + DR_CACHE_SIZE)
		snprintf(area, sizeof(area), "DR cache+%x", pc - DR_CACHE_BASE);
	else if (pc >= SheepMem::Base() && pc < SheepMem::End())
		snprintf(area, sizeof(area), "emulator's area+%x", pc - (uint32)SheepMem::Base());
	else if (pc >= RAMBase && pc < RAMBase + RAMSize)
		snprintf(area, sizeof(area), pc < RAMBase + 0x3000 ? "low memory" : "RAM");
	else
		snprintf(area, sizeof(area), "outside guest memory");
	char name[128] = "";
	const bool named = fault_routine_name(pc, name, sizeof(name));
	char app[40] = "";
	if (dump_word_readable(0x910) && dump_word_readable(0x92c)) {
		const int len = ReadMacInt8(0x910) & 31;
		for (int i = 0; i < len; i++) {
			const uint8 c = ReadMacInt8(0x911 + i);
			app[i] = (c >= 0x20 && c < 0x7f) ? c : '?';
		}
		app[len] = 0;
	}
	snprintf(buf, size, "%s%s%s%s, program '%s'", area, named ? " (" : "", name, named ? ")" : "", app);
}

// An illegal instruction, a taken trap or an sc that nothing answers
void sheepshaver_cpu::illegal_seen(powerpc_cpu *cpu, uint32 opcode)
{
	sheepshaver_cpu * const c = static_cast<sheepshaver_cpu *>(cpu);
	char where[256], line[512];
	if (FaultIgnored(FAULT_ILLEGAL)) {
		// execute_illegal() steps over it. A line for the first at each
		// place (every one with SS_FAULT_LOG=1)
		if (!FaultLogWanted(FAULT_ILLEGAL, c->pc()))
			return;
		fault_where(c->pc(), where, sizeof(where));
		snprintf(line, sizeof(line), "Illegal instruction at %08x, opcode = %08x, lr %08x, %s\n", c->pc(), opcode, c->lr(), where);
		FaultWrite(line);
		return;
	}

	// No program interrupt reaches the guest here: say where it was and
	// leave, as for a memory fault that cannot be skipped
	fault_where(c->pc(), where, sizeof(where));
	fprintf(stderr, "Illegal instruction at %08x, opcode = %08x, lr %08x, %s\n", c->pc(), opcode, c->lr(), where);
	c->dump_registers();
	c->dump_log();
	dump_disassembly(c->pc(), 8, 8);
	fprintf(stderr, "The emulator stops here (%s)\n",
		StrictMode() ? "strict mode" : "prefs: ignoreillegal true steps over such instructions");
	FaultStop("an illegal instruction");
}

// A guest access that is skipped (ignoresegv): a line for the first at
// each place (every one with SS_FAULT_LOG=1). It runs in the memory
// fault's handler: no allocation, no stdio buffer.
void sheepshaver_cpu::bad_access_seen(uint32 pc, uintptr addr)
{
	if (!FaultLogWanted(FAULT_ACCESS, pc))
		return;
	char where[256], line[512];
	fault_where(pc, where, sizeof(where));
	snprintf(line, sizeof(line), "Bad access skipped at %08x, address %08x, opcode = %08x, lr %08x, %s\n", pc,
		(unsigned)(addr - (uintptr)RAMBaseHost + RAMBase), dump_word_readable(pc) ? ReadMacInt32(pc) : 0, lr(), where);
	FaultWrite(line);
}

// The fault handler below said what it could not handle; the state dumper
// then has nothing to add
static bool fault_reported = false;

// A guest access that should have been stepped over (ignoresegv, the ROM,
// the zero page) and was not, because the host instruction is one the
// skipper does not know: sigsegv.cpp has named the instruction; this adds
// where the guest was. The process then ends at the fault.
void sigsegv_dump_guest_state(sigsegv_info_t *sip)
{
	if (fault_reported || ppc_cpu == NULL)
		return;
	fault_reported = true;
	const uint32 pc = ppc_cpu->pc();
	char where[256];
	fault_where(pc, where, sizeof(where));
	fprintf(stderr, "  guest address %08x, pc %08x, lr %08x, %s\n",
		(unsigned)((uintptr)sigsegv_get_fault_address(sip) - (uintptr)RAMBaseHost + RAMBase), pc, ppc_cpu->lr(), where);
	dump_registers();
	dump_log();
	dump_disassembly(pc, 8, 8);
	fflush(stderr);
}

sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip)
{
#if ENABLE_VOSF
	// Handle screen fault
	extern bool Screen_fault_handler(sigsegv_info_t *sip);
	if (Screen_fault_handler(sip))
		return SIGSEGV_RETURN_SUCCESS;
#endif

	const uintptr addr = (uintptr)sigsegv_get_fault_address(sip);
#if HAVE_SIGSEGV_SKIP_INSTRUCTION
	// Ignore writes to ROM
	if ((addr - (uintptr)ROMBaseHost) < ROM_SIZE)
		return SIGSEGV_RETURN_SKIP_INSTRUCTION;

	// Get program counter of target CPU
	sheepshaver_cpu * const cpu = ppc_cpu;
	if (cpu == NULL) {
		// After exit_emul_ppc(): a host fault, not the guest's
		fprintf(stderr, "SIGSEGV with no CPU: pc %p, address %p\n", sigsegv_get_fault_instruction_address(sip), (void *)addr);
		return SIGSEGV_RETURN_FAILURE;
	}
	const uint32 pc = cpu->pc();
	
	// Fault in Mac ROM or RAM?
	bool mac_fault = (pc >= ROMBase && pc < (ROMBase + ROM_AREA_SIZE)) || (pc >= RAMBase && pc < (RAMBase + RAMSize)) || (pc >= DR_CACHE_BASE && pc < (DR_CACHE_BASE + DR_CACHE_SIZE));
#if PPC_A64_JIT
	// Compiled blocks also run code in SheepMem, and pc() is where the
	// block began, not the instruction that faulted
	if (ppc_jit_a64_enabled && pc >= SheepMem::Base() && pc < SheepMem::End())
		mac_fault = true;
#endif
	if (mac_fault) {

		// "VM settings" during MacOS 8 installation
		if (pc == ROMBase + 0x488160 && cpu->gpr(20) == 0xf8000000)
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	
		// MacOS 8.5 installation
		else if (pc == ROMBase + 0x488140 && cpu->gpr(16) == 0xf8000000)
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	
		// MacOS 8 serial drivers on startup
		else if (pc == ROMBase + 0x48e080 && (cpu->gpr(8) == 0xf3012002 || cpu->gpr(8) == 0xf3012000))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	
		// MacOS 8.1 serial drivers on startup
		else if (pc == ROMBase + 0x48c5e0 && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
		else if (pc == ROMBase + 0x4a10a0 && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
	
		// MacOS 8.6 serial drivers on startup (with DR Cache and OldWorld ROM)
		else if ((pc - DR_CACHE_BASE) < DR_CACHE_SIZE && (cpu->gpr(16) == 0xf3012002 || cpu->gpr(16) == 0xf3012000))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
		else if ((pc - DR_CACHE_BASE) < DR_CACHE_SIZE && (cpu->gpr(20) == 0xf3012002 || cpu->gpr(20) == 0xf3012000))
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;

		// Ignore writes to the zero page
		else if ((uint32)(addr - SheepMem::ZeroPage()) < (uint32)SheepMem::PageSize())
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;

		// Ignore all other faults, if requested
		if (FaultIgnored(FAULT_ACCESS)) {
			cpu->bad_access_seen(pc, addr);
#ifdef ENABLE_SEAMLESS
			// Skipped silently otherwise; they are worth knowing about when
			// a guest application goes wrong afterwards
			static int logged = 0;
			if (logged < 400) {
				logged++;
				core_hooks::seamless->debug_log("guest bad access skipped: pc %08x lr %08x address %08x, app '%.*s', Ticks %u", pc, cpu->lr(),
					(unsigned)(addr - (uintptr)RAMBaseHost + RAMBase), (int)ReadMacInt8(0x910) & 31, (const char *)Mac2HostAddr(0x911), (unsigned)ReadMacInt32(0x16a));
			}
#endif
			return SIGSEGV_RETURN_SKIP_INSTRUCTION;
		}
	}
#else
#error "FIXME: You don't have the capability to skip instruction within signal handlers"
#endif

	fault_reported = true;
	fprintf(stderr, "SIGSEGV\n");
	fprintf(stderr, "  pc %p\n", sigsegv_get_fault_instruction_address(sip));
	fprintf(stderr, "  ea %p\n", sigsegv_get_fault_address(sip));
	dump_registers();
	dump_log();
	dump_disassembly(pc, 8, 8);

	enter_mon();
#if HAVE_MACH_EXCEPTIONS
	// The faulting thread is suspended while this exception-server thread runs.
	// QuitEmulator() would destroy SDL/AppKit windows off the main thread;
	// dispatching shutdown to the suspended thread would deadlock instead.
	// Let the Mach backend forward the original exception.
	FaultStopsInHandler();
#else
	// In strict mode the fault goes back to the system, for a core
	if (!FaultStopsInHandler())
		QuitEmulator();
#endif

	return SIGSEGV_RETURN_FAILURE;
}

/*
 *  Initialize CPU emulation
 */

#if PPC_A64_JIT
/*
 *  SS_JIT_SELFTEST=1, before the ROM starts: each case runs a routine
 *  until the JIT has compiled it, rewrites it with one kind of guest store
 *  and no cache flush (as Quake's QVM compiler does), then runs it again,
 *  which must run the new code. The rewriting code runs once compiled and
 *  once interpreted (from the kernel data area, which the JIT leaves alone). Code
 *  that only the interpreter has seen is not covered: its decode cache
 *  still waits for icbi, so the case that rewrites itself is skipped there.
 *  The new code is reached directly, through a chained bl and through
 *  bctrl (as Quake calls its compiled QVM code).
 *  One line per case on standard error; the emulator then exits, with
 *  status 1 if any case failed.
 */
int sheepshaver_cpu::jit_self_test()
{
	enum { LI1 = 0x38600001, LI2 = 0x38600002, BLR = 0x4e800020, NOP = 0x60000000 };
	struct test_case {
		const char *name;
		uint32 code[6];			// The rewriting routine, ending in blr
		bool own;				// It rewrites itself: the target is code + 12
		bool straddle;			// The target crosses into the next page, and
								// only its part there is rewritten
		bool cross;				// The target starts a line, and the store
								// starts 4 bytes before it, in a line
								// without code
	};
	static const test_case cases[] = {
		{ "stw",       { 0x90850000, BLR } },							// stw r4,0(r5)
		{ "stwu",      { 0x94850000, BLR } },							// stwu r4,0(r5)
		{ "stwx",      { 0x7c80292e, BLR } },							// stwx r4,0,r5
		{ "stwbrx",    { 0x7c802d2c, BLR } },							// stwbrx r4,0,r5
		{ "stb x4",    { 0x98c50000, 0x98e50001, 0x99050002, 0x99250003, BLR } },
		{ "sth x2",    { 0xb0c50000, 0xb0e50002, BLR } },
		{ "stmw",      { 0xbf850000, BLR } },							// stmw r28,0(r5)
		{ "copy loop", { 0x84e60004, 0x94e50004, 0x4200fff8, BLR } },	// lwzu r7,4(r6); stwu r7,4(r5); bdnz
		{ "stfd",      { 0xc8260000, 0xd8250000, BLR } },				// lfd f1,0(r6); stfd f1,0(r5)
		{ "stfs",      { 0xc0260000, 0xd0250000, BLR } },				// lfs f1,0(r6); stfs f1,0(r5)
		{ "stfd cross", { 0xc8260000, 0xd8250000, BLR }, false, false, true },
		{ "stvx",      { 0x7c2030ce, 0x7c2029ce, BLR } },				// lvx v1,0,r6; stvx v1,0,r5
		{ "stwcx.",    { 0x7ce02828, 0x7c80292d, BLR } },				// lwarx r7,0,r5; stwcx. r4,0,r5
		{ "stswi",     { 0x7c8525aa, BLR } },							// stswi r4,r5,4
		{ "own block", { 0x9085000c, NOP, NOP, LI1, BLR }, true },		// stw r4,12(r5) over the li below
		{ "page tail", { 0x90850000, BLR }, false, true },				// stw r4,0(r5)
	};
	const int n_cases = sizeof(cases) / sizeof(cases[0]);
	const uint32 area = RAMBase + 0x100000, area_size = 0x48000;
	const uint32 dr_area = KERNEL_DATA_BASE + 0x400, dr_size = 0x400;
	uint8 *save = (uint8 *)malloc(area_size), *dr_save = (uint8 *)malloc(dr_size);
	memcpy(save, Mac2HostAddr(area), area_size);
	memcpy(dr_save, Mac2HostAddr(dr_area), dr_size);

	int fails = 0, runs = 0;
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < n_cases; i++) {
			const test_case &c = cases[i];
			if (pass == 1 && c.own)
				continue;
			// Each case in its own two pages: target, callers, data; the
			// rewriting routine in the same page (compiled) or in the
			// kernel data (interpreted)
			const uint32 page = area + (pass * n_cases + i) * 0x2000;
			const uint32 rewriter = pass == 0 ? page + 0x100 : dr_area + i * 0x40;
			const uint32 target = c.own ? rewriter + 12 : c.straddle ? page + 0xff8 : c.cross ? page + 0x80 : page;
			const uint32 rewritten = c.straddle ? target + 8 : c.cross ? target - 4 : target;
			const uint32 caller = page + 0x200, icaller = page + 0x280, data = page + 0x300;
			for (int k = 0; k < 6; k++)
				WriteMacInt32(rewriter + 4 * k, c.code[k]);
			if (c.straddle) {
				WriteMacInt32(target, NOP);
				WriteMacInt32(target + 4, NOP);
				WriteMacInt32(target + 8, LI1);
				WriteMacInt32(target + 12, BLR);
			} else if (!c.own) {
				WriteMacInt32(target, LI1);
				WriteMacInt32(target + 4, BLR);
			}
			WriteMacInt32(caller, 0x7d8802a6);											// mflr r12
			WriteMacInt32(caller + 4, 0x48000001 | ((target - (caller + 4)) & 0x03fffffc));	// bl target
			WriteMacInt32(caller + 8, 0x7d8803a6);										// mtlr r12
			WriteMacInt32(caller + 12, BLR);
			WriteMacInt32(icaller, 0x7d8802a6);											// mflr r12
			WriteMacInt32(icaller + 4, 0x3d600000 | (target >> 16));					// lis r11,target@h
			WriteMacInt32(icaller + 8, 0x616b0000 | (target & 0xffff));					// ori r11,r11,target@l
			WriteMacInt32(icaller + 12, 0x7d6903a6);									// mtctr r11
			WriteMacInt32(icaller + 16, 0x4e800421);									// bctrl
			WriteMacInt32(icaller + 20, 0x7d8803a6);									// mtlr r12
			WriteMacInt32(icaller + 24, BLR);
			WriteMacInt32(data, LI2);
			WriteMacInt32(data + 4, BLR);
			invalidate_cache();					// The host wrote all that

			// Compile and run the old code, directly and through the callers
			uint32 before = 0;
			for (int k = 0; k < 3; k++) {
				gpr(3) = 0; execute_ppc(target); before |= gpr(3);
				gpr(3) = 0; execute_ppc(caller); before |= gpr(3);
				gpr(3) = 0; execute_ppc(icaller); before |= gpr(3);
			}

			gpr(4) = LI2; gpr(5) = c.own ? rewriter : rewritten;
			if (c.code[0] == 0x7c802d2c)	// stwbrx: LI2 byte-reversed
				gpr(4) = 0x02006038;
			if (c.code[0] >> 26 == 38)		// stb x4
				gpr(6) = 0x38, gpr(7) = 0x60, gpr(8) = 0x00, gpr(9) = 0x02;
			if (c.code[0] >> 26 == 44)		// sth x2
				gpr(6) = 0x3860, gpr(7) = 0x0002;
			if (c.code[0] == 0x84e60004)	// copy loop
				gpr(5) = target - 4, gpr(6) = data - 4, ctr() = 2;
			if (c.code[0] == 0xc8260000 || c.code[0] == 0xc0260000 || c.code[0] == 0x7c2030ce)	// stfd, stfs, stvx
				gpr(6) = data;
			if (c.cross) {					// stfd: a nop, then li r3,2
				WriteMacInt32(data - 4, NOP);
				gpr(6) = data - 4;
			}
			gpr(28) = LI2; gpr(29) = BLR; gpr(30) = NOP; gpr(31) = NOP;
			gpr(3) = 0;
			execute_ppc(rewriter);
			const uint32 own_first = gpr(3);
			if (!c.own) {
				gpr(3) = 0; execute_ppc(target);
			} else {
				gpr(4) = LI2; gpr(5) = rewriter;
				gpr(3) = 0; execute_ppc(rewriter);
			}
			const uint32 direct = gpr(3);
			gpr(3) = 0; execute_ppc(caller);
			const uint32 chained = gpr(3);
			gpr(3) = 0; execute_ppc(icaller);
			const uint32 indirect = gpr(3);
			const bool ok = before == 1 && direct == 2 && chained == 2 && indirect == 2;
			fails += !ok;
			runs++;
			if (c.own)
				fprintf(stderr, "PPC-JIT-A64-SELFTEST: %-9s %-11s %s (old code %u; new code %u, through bl %u, through bctrl %u; the run that rewrote it got %u)\n",
						c.name, pass ? "interpreted" : "compiled", ok ? "ok" : "FAILED", before, direct, chained, indirect, own_first);
			else
				fprintf(stderr, "PPC-JIT-A64-SELFTEST: %-9s %-11s %s (old code %u; new code %u, through bl %u, through bctrl %u)\n",
						c.name, pass ? "interpreted" : "compiled", ok ? "ok" : "FAILED", before, direct, chained, indirect);
		}
	}

	// Floating point: one routine of FP operations on awkward operands, each
	// followed by stores of its result and of FPSCR (or of CR, for the
	// compares). It runs interpreted, then compiled, under four FPSCR
	// settings; the two runs must store the same bits. Then sets of
	// arithmetic on NaNs, whose results must also follow the PowerPC rules.
	{
		static const uint64 in[] = {
			0,
			0x3ff8000000000000ULL,	// f1  1.5
			0xc002000000000000ULL,	// f2  -2.25
			0x0000000000000000ULL,	// f3  +0
			0x8000000000000000ULL,	// f4  -0
			0x7ff0000000000000ULL,	// f5  +inf
			0xfff0000000000000ULL,	// f6  -inf
			0x7ff8000000001234ULL,	// f7  quiet NaN
			0x7ff0000000005678ULL,	// f8  signalling NaN
			0x0000000000000003ULL,	// f9  double denormal
			0x37b16c262777579cULL,	// f10 1e-40, a float denormal
			0x7e37e43c8800759cULL,	// f11 1e300
			0x41e65a0bc0000000ULL,	// f12 3e9
			0xc1e65a0bc0000000ULL,	// f13 -3e9
			0xc1e0000000000000ULL,	// f14 -2^31
			0x3fd5555555555555ULL,	// f15 1/3
			0xbfe8000000000000ULL,	// f16 -0.75
			0x41dfffffffe00000ULL,	// f17 2^31 - 0.5 (just under)
			0xc1e0000000100000ULL,	// f18 -2^31 - 0.5
			0x39b4484bfeebc2a0ULL,	// f19 1e-30
			0xb7b16c262777579cULL,	// f20 -1e-40
			0x3ff2000000000000ULL,	// f21 1.125
			// For stfs only: exponents at the edges of the single denormals
			0x3698000000000000ULL,	// f22 1.5 * 2^-150, exponent 873
			0x36a8000000000000ULL,	// f23 1.5 * 2^-149, exponent 874
			0x3808000000000000ULL,	// f24 1.5 * 2^-127, exponent 896
			0xb818000000000000ULL,	// f25 -1.5 * 2^-126, exponent 897
			// NaNs whose payloads single precision keeps
			0xfff8400000000000ULL,	// f26 quiet NaN, negative
			0xfff2000000000000ULL,	// f27 signalling NaN, negative
			0x7ff1000000000000ULL,	// f28 signalling NaN
			0x7ffc000000000000ULL,	// f29 quiet NaN
		};
		#define FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
		#define FX(x, d, b) FA(63, 0, d, 0, b, 0) | ((x) << 1)
		#define FCMP(x, crf, a, b) ((63u << 26) | ((crf) << 23) | ((a) << 16) | ((b) << 11) | ((x) << 1))
		static const uint32 ops_main[] = {
			FA(63, 21, 0, 1, 15, 0), FA(63, 21, 0, 5, 6, 0), FA(63, 21, 0, 7, 8, 0), FA(63, 21, 0, 3, 4, 0),	// fadd
			FA(63, 20, 0, 1, 1, 0), FA(63, 20, 0, 9, 3, 0), FA(63, 20, 0, 8, 1, 0),						// fsub
			FA(63, 25, 0, 11, 0, 11), FA(63, 25, 0, 19, 0, 19), FA(63, 25, 0, 4, 0, 5),					// fmul
			FA(63, 18, 0, 1, 3, 0), FA(63, 18, 0, 3, 3, 0), FA(63, 18, 0, 9, 12, 0), FA(63, 18, 0, 2, 7, 0),	// fdiv
			FA(63, 29, 0, 1, 2, 15), FA(63, 29, 0, 1, 8, 7), FA(63, 28, 0, 1, 2, 15), FA(63, 28, 0, 1, 21, 16),	// fmadd, fmsub
			FA(63, 31, 0, 1, 21, 16), FA(63, 31, 0, 7, 1, 8), FA(63, 30, 0, 1, 21, 16), FA(63, 30, 0, 1, 2, 15),	// fnmadd, fnmsub
			FA(59, 21, 0, 1, 15, 0), FA(59, 21, 0, 11, 3, 0), FA(59, 20, 0, 9, 3, 0), FA(59, 20, 0, 7, 1, 0),	// fadds, fsubs
			FA(59, 25, 0, 10, 0, 1), FA(59, 25, 0, 20, 0, 1), FA(59, 25, 0, 19, 0, 19),					// fmuls
			FA(59, 18, 0, 1, 15, 0), FA(59, 18, 0, 2, 3, 0),												// fdivs
			FA(59, 29, 0, 10, 3, 1), FA(59, 28, 0, 1, 2, 15), FA(59, 31, 0, 10, 3, 1), FA(59, 31, 0, 7, 8, 1),	// fmadds, fmsubs, fnmadds
			FA(59, 30, 0, 10, 3, 1), FA(59, 30, 0, 1, 2, 15), FA(59, 31, 0, 1, 21, 16),					// fnmsubs, fnmadds
			FX(12, 0, 15), FX(12, 0, 10), FX(12, 0, 11), FX(12, 0, 8), FX(12, 0, 20),					// frsp
			FX(15, 0, 16), FX(15, 0, 2), FX(15, 0, 12), FX(15, 0, 13), FX(15, 0, 14),					// fctiwz
			FX(15, 0, 7), FX(15, 0, 17), FX(15, 0, 18), FX(15, 0, 6), FX(15, 0, 5),
			FA(63, 23, 0, 2, 15, 1), FA(63, 23, 0, 4, 15, 1), FA(63, 23, 0, 7, 15, 1), FA(63, 23, 0, 3, 15, 1),	// fsel
			FCMP(0, 1, 1, 2), FCMP(0, 0, 2, 1), FCMP(0, 7, 3, 4), FCMP(32, 3, 7, 1), FCMP(0, 6, 5, 5), FCMP(32, 2, 6, 5),	// fcmpu, fcmpo
		};
		// Multiply-adds on NaNs, checked against the PowerPC rules as well:
		// a NaN in each operand, of each sign, signalling (s) and quiet (q)
		#define NAN6(o, x, s, q) FA(o, x, 0, s, 1, 21), FA(o, x, 0, q, 1, 21), FA(o, x, 0, 1, s, 21), FA(o, x, 0, 1, q, 21), FA(o, x, 0, 1, 21, s), FA(o, x, 0, 1, 21, q)
		static const uint32 ops_nan[] = {
			NAN6(63, 29, 27, 29), NAN6(63, 28, 27, 29), NAN6(63, 31, 27, 29), NAN6(63, 30, 27, 29),	// fmadd, fmsub, fnmadd, fnmsub
			NAN6(59, 29, 28, 26), NAN6(59, 28, 28, 26), NAN6(59, 31, 28, 26), NAN6(59, 30, 28, 26),	// and their single forms
			// More than one NaN: frA's, then frB's, then frC's, signalling or not
			FA(63, 31, 0, 29, 27, 28), FA(63, 30, 0, 1, 29, 27), FA(59, 29, 0, 1, 26, 28), FA(63, 28, 0, 26, 28, 27),
			// Invalid operations: the default NaN, positive; but a NaN in frB still wins
			FA(63, 31, 0, 5, 1, 3), FA(63, 30, 0, 5, 5, 1), FA(59, 31, 0, 5, 1, 3), FA(63, 31, 0, 5, 29, 3), FA(59, 30, 0, 3, 26, 5),
			// A quiet NaN in frA and a signalling one in frC only
			FA(63, 29, 0, 29, 1, 27), FA(59, 31, 0, 26, 1, 28),
		};
		// fadd, fsub and fdiv on NaNs (frA, frB), and fmul (frA, frC): a NaN in
		// each operand; a quiet NaN in frA with a signalling one in the other,
		// which the host would take; and pairs of distinct NaNs, for operands
		// swapped. s and q are a signalling and a quiet NaN, s2 and q2 others.
		#define NAN8(o, x, s, q, s2, q2) FA(o, x, 0, s, 1, 0), FA(o, x, 0, q, 1, 0), FA(o, x, 0, 1, s, 0), FA(o, x, 0, 1, q, 0), \
			FA(o, x, 0, q, s, 0), FA(o, x, 0, s, q, 0), FA(o, x, 0, q, q2, 0), FA(o, x, 0, s, s2, 0)
		#define NAN8C(o, s, q, s2, q2) FA(o, 25, 0, s, 0, 1), FA(o, 25, 0, q, 0, 1), FA(o, 25, 0, 1, 0, s), FA(o, 25, 0, 1, 0, q), \
			FA(o, 25, 0, q, 0, s), FA(o, 25, 0, s, 0, q), FA(o, 25, 0, q, 0, q2), FA(o, 25, 0, s, 0, s2)
		static const uint32 ops_nan2[] = {
			NAN8(63, 21, 27, 29, 28, 26), NAN8(63, 20, 27, 29, 28, 26), NAN8C(63, 27, 29, 28, 26), NAN8(63, 18, 27, 29, 28, 26),
			// Invalid operations: inf - inf, 0 * inf, 0 / 0, inf / inf
			FA(63, 21, 0, 5, 6, 0), FA(63, 20, 0, 5, 5, 0), FA(63, 25, 0, 3, 0, 5), FA(63, 18, 0, 3, 3, 0), FA(63, 18, 0, 5, 6, 0),
		};
		static const uint32 ops_nan2s[] = {	// The same in single precision, the signs the other way
			NAN8(59, 21, 28, 26, 27, 29), NAN8(59, 20, 28, 26, 27, 29), NAN8C(59, 28, 26, 27, 29), NAN8(59, 18, 28, 26, 27, 29),
			FA(59, 21, 0, 6, 5, 0), FA(59, 20, 0, 6, 6, 0), FA(59, 25, 0, 5, 0, 4), FA(59, 18, 0, 4, 3, 0), FA(59, 18, 0, 6, 5, 0),
		};
		static const struct { const uint32 *ops; int n; const char *name; } sets[] = {
			{ ops_main, sizeof(ops_main) / sizeof(ops_main[0]), "fp" },
			{ ops_nan, sizeof(ops_nan) / sizeof(ops_nan[0]), "fp-nan" },
			{ ops_nan2, sizeof(ops_nan2) / sizeof(ops_nan2[0]), "fp-nan2" },
			{ ops_nan2s, sizeof(ops_nan2s) / sizeof(ops_nan2s[0]), "fp-nan2s" },
		};
		#undef NAN6
		#undef NAN8
		#undef NAN8C
		#undef FA
		#undef FX
		#undef FCMP
		const int n_in = sizeof(in) / sizeof(in[0]);
		for (int set = 0; set < (int)(sizeof(sets) / sizeof(sets[0])); set++) {
		const uint32 *ops = sets[set].ops;
		const int n_ops = sets[set].n;	// At most 63: 16 bytes each below LS
		const char *set_name = sets[set].name;
			static const struct { uint32 fpscr; int round; const char *name; } modes[] = {
				{ 0x00, FE_TONEAREST, "nearest" },
				{ 0x80, FE_TONEAREST, "VE set" },
				{ 0x01, FE_TOWARDZERO, "to zero" },
				{ 0x03, FE_DOWNWARD, "downward" },
			};
			const uint32 code = area + 0x40000, out[2] = { area + 0x42000, area + 0x43000 };	// After the cases' pages
			uint32 p = code;
			for (int k = 0; k < n_ops; k++) {
				const bool cmp = ops[k] >> 26 == 63 && ((ops[k] >> 1) & 0x3ff) % 32 == 0;
				if (cmp && ((ops[k] >> 23) & 7) == 0) {
					WriteMacInt32(p, 0x7ce73b79); p += 4;						// or. r7,r7,r7: CR0 pending
				}
				WriteMacInt32(p, ops[k]); p += 4;
				if (cmp) {
					WriteMacInt32(p, 0x7cc00026); p += 4;						// mfcr r6
					WriteMacInt32(p, 0x90c50000 | (k * 16)); p += 4;			// stw r6,k*16(r5)
				} else {
					WriteMacInt32(p, 0xd8050000 | (k * 16)); p += 4;			// stfd f0,k*16(r5)
				}
				WriteMacInt32(p, 0xfc00048e); p += 4;							// mffs f0
				WriteMacInt32(p, 0xd8050008 | (k * 16)); p += 4;				// stfd f0,k*16+8(r5)
			}
			// Then loads and stores, from LS on in the output: each input
			// through stfs and lfs, float words through lfs and stfs, and the
			// indexed, update and unaligned forms. r10 points at the words,
			// r8 = 8, r9 = output + 0x800; r10 and r9 are stored at the end.
			static const uint32 words[] = {
				0x7fa00001, 0x00000001, 0x80400000, 0xff800000,				// SNaN, denormals, -inf
				0x3f800000, 0x7fc00000, 0x807fffff, 0x38600002,
			};
			const int n_words = sizeof(words) / sizeof(words[0]);
			enum { LS = 0x400 };
			const uint32 words_at = area + 0x44000;
			for (int k = 1; k < (int)(sizeof(in) / sizeof(in[0])); k++) {
				WriteMacInt32(p, 0xd0050000 | (k << 21) | (LS + k * 16)); p += 4;		// stfs fk,LS+k*16(r5)
				WriteMacInt32(p, 0xc0050000 | (LS + k * 16)); p += 4;				// lfs f0,LS+k*16(r5)
				WriteMacInt32(p, 0xd8050000 | (LS + k * 16 + 8)); p += 4;			// stfd f0,LS+k*16+8(r5)
			}
			for (int j = 0; j < n_words; j++) {
				const uint32 o = LS + 0x200 + j * 16;
				WriteMacInt32(p, 0xc00a0000 | (j * 4)); p += 4;						// lfs f0,j*4(r10)
				WriteMacInt32(p, 0xd8050000 | o); p += 4;							// stfd f0,o(r5)
				WriteMacInt32(p, 0xd0050000 | (o + 8)); p += 4;					// stfs f0,o+8(r5)
			}
			static const uint32 ls_forms[] = {
				0x7c0a44ae,		// lfdx f0,r10,r8: words 2 and 3
				0x7c0945ae,		// stfdx f0,r9,r8
				0x7c2a446e,		// lfsux f1,r10,r8: r10 += 8
				0xdc290010,		// stfdu f1,16(r9)
				0xd5e90004,		// stfsu f15,4(r9): r9 4-aligned from here
				0xcc4a0004,		// lfdu f2,4(r10): unaligned
				0x7c4945ee,		// stfdux f2,r9,r8: unaligned
				0x7d69452e,		// stfsx f11,r9,r8: 1e300
				0x7c69442e,		// lfsx f3,r9,r8
				0xd8650840,		// stfd f3,0x840(r5)
				0x7c8944ee,		// lfdux f4,r9,r8
				0xd8850848,		// stfd f4,0x848(r5)
				0x91450850,		// stw r10,0x850(r5)
				0x7d254850,		// subf r9,r5,r9
				0x91250854,		// stw r9,0x854(r5)
			};
			for (int j = 0; j < (int)(sizeof(ls_forms) / sizeof(ls_forms[0])); j++) {
				WriteMacInt32(p, ls_forms[j]); p += 4;
			}
			// Then the operations again, from RUN on in the output, with no mffs
			// between them, so that the JIT leaves out the FPRF updates that a
			// later one overwrites; mffs only at the end.
			enum { RUN = 0x860 };
			for (int k = 0; k < n_ops; k++) {
				WriteMacInt32(p, ops[k]); p += 4;
				WriteMacInt32(p, 0xd8050000 | (RUN + k * 8)); p += 4;			// stfd f0,RUN+k*8(r5)
			}
			WriteMacInt32(p, 0xfc00048e); p += 4;								// mffs f0
			WriteMacInt32(p, 0xd8050000 | (RUN + n_ops * 8)); p += 4;			// stfd f0,RUN+n_ops*8(r5)
			const uint32 out_size = RUN + (n_ops + 1) * 8;
			WriteMacInt32(p, BLR);
			invalidate_cache();
			const uint32 saved_fpscr = fpscr();
			for (int m = 0; m < 4; m++) {
				uint32 end_fpscr[2], end_cr[2];
				for (int jit = 0; jit < 2; jit++) {
					Mac_memset(out[jit], 0, out_size);
					for (int j = 0; j < n_words; j++)
						WriteMacInt32(words_at + j * 4, words[j]);
					ppc_jit_a64_enabled = jit;
					for (int i = 0; i < 32; i++)
						fpr_dw(i) = i < n_in ? in[i] : 0;
					fpscr() = modes[m].fpscr;
					cr().set(0x12345678);
					gpr(5) = out[jit]; gpr(7) = 0x80000000;
					gpr(10) = words_at; gpr(8) = 8; gpr(9) = out[jit] + 0x800;
					fesetround(modes[m].round);
					execute_ppc(code);
					fesetround(FE_TONEAREST);
					end_fpscr[jit] = fpscr(); end_cr[jit] = cr().get();
				}
				ppc_jit_a64_enabled = true;
				int bad = -1, ls_bad = -1;
				for (int k = 0; k < n_ops && bad < 0; k++)
					if (memcmp(Mac2HostAddr(out[0] + k * 16), Mac2HostAddr(out[1] + k * 16), 16))
						bad = k;
				for (uint32 o = LS; o < out_size && ls_bad < 0; o += 4)
					if (ReadMacInt32(out[0] + o) != ReadMacInt32(out[1] + o))
						ls_bad = o;
				// The NaN sets: the interpreted result is the first NaN of frA,
				// frB and frC, made quiet, sign kept, or else the default NaN.
				// An operand an operation does not have is f0, here +0. With
				// VE set, an invalid operation leaves frD as it was (32-bit
				// PowerPC Programming Environments Manual, 3.3.6.1.1 and its
				// Table 3-12): f0, which is the mffs of the operation before.
				// Invalid there: a signalling NaN operand; and, with no NaN,
				// inf - inf by add or subtract, inf / inf, 0 / 0 and inf * 0;
				// inf * 0 in a multiply-add whatever its addend.
				int rule_bad = -1;
				uint64 rule_want = 0;
				for (int k = 0; set && k < n_ops && rule_bad < 0; k++) {
					static const int field[3] = { 16, 11, 6 };	// frA, frB, frC
					const uint32 xo = (ops[k] >> 1) & 31;
					const bool fma = xo >= 28;
					// The operands this operation has: frA and frB, or frA and frC
					// for fmul, or all three
					const bool has[3] = { true, xo != 25, fma || xo == 25 };
					uint64 v[3];
					bool any_nan = false, any_snan = false;
					rule_want = 0x7ff8000000000000ULL;
					for (int f = 0; f < 3; f++) {
						const int r = (ops[k] >> field[f]) & 31;
						v[f] = r < n_in ? in[r] : 0;
						if (!has[f] || (v[f] << 1) <= (0x7ff0000000000000ULL << 1))
							continue;
						if (!any_nan)
							rule_want = v[f] | 0x0008000000000000ULL;
						any_nan = true;
						any_snan |= !(v[f] & 0x0008000000000000ULL);
					}
					#define F_INF(x) (((x) << 1) == (0x7ff0000000000000ULL << 1))
					#define F_ZERO(x) (((x) << 1) == 0)
					#define F_NEG(x) ((x) >> 63)
					const uint64 a = v[0], b = v[1], c = v[2];
					const bool inf_zero = (F_INF(a) && F_ZERO(c)) || (F_ZERO(a) && F_INF(c));
					bool invalid = any_snan || (fma && inf_zero);
					if (!any_nan) {
						switch (xo) {
						case 21: invalid |= F_INF(a) && F_INF(b) && F_NEG(a) != F_NEG(b); break;	// fadd
						case 20: invalid |= F_INF(a) && F_INF(b) && F_NEG(a) == F_NEG(b); break;	// fsub
						case 25: invalid |= inf_zero; break;										// fmul
						case 18: invalid |= (F_INF(a) && F_INF(b)) || (F_ZERO(a) && F_ZERO(b)); break;	// fdiv
						default:	// The multiply-adds: an infinite product less an infinite frB
							if ((F_INF(a) || F_INF(c)) && !inf_zero && F_INF(b))
								invalid |= (F_NEG(a) ^ F_NEG(c) ^ F_NEG(b)) != (xo == 28 || xo == 30);
						}
					}
					#undef F_INF
					#undef F_ZERO
					#undef F_NEG
					if (invalid && (modes[m].fpscr & 0x80))
						rule_want = k ? ReadMacInt64(out[0] + (k - 1) * 16 + 8) : in[0];
					if (ReadMacInt64(out[0] + k * 16) != rule_want)
						rule_bad = k;
				}
				if (rule_bad >= 0)
					fprintf(stderr, "PPC-JIT-A64-SELFTEST: %s %-8s FAILED the PowerPC rule at %08x: interpreted %016llx, want %016llx\n",
							set_name, modes[m].name, ops[rule_bad],
							(unsigned long long)ReadMacInt64(out[0] + rule_bad * 16), (unsigned long long)rule_want);
				const bool ok = bad < 0 && ls_bad < 0 && rule_bad < 0 && end_fpscr[0] == end_fpscr[1] && end_cr[0] == end_cr[1];
				fails += !ok;
				runs++;
				if (ls_bad >= 0)
					fprintf(stderr, "PPC-JIT-A64-SELFTEST: %s %-8s FAILED in the %s at +%03x: interpreted %08x, compiled %08x\n",
							set_name, modes[m].name, ls_bad < RUN ? "loads and stores" : "run without mffs",
							ls_bad, ReadMacInt32(out[0] + ls_bad), ReadMacInt32(out[1] + ls_bad));
				if (bad >= 0)
					fprintf(stderr, "PPC-JIT-A64-SELFTEST: %s %-8s FAILED at %08x: interpreted %016llx fpscr %016llx, compiled %016llx fpscr %016llx\n",
							set_name, modes[m].name, ops[bad],
							(unsigned long long)ReadMacInt64(out[0] + bad * 16), (unsigned long long)ReadMacInt64(out[0] + bad * 16 + 8),
							(unsigned long long)ReadMacInt64(out[1] + bad * 16), (unsigned long long)ReadMacInt64(out[1] + bad * 16 + 8));
				else if (ls_bad < 0)
					fprintf(stderr, "PPC-JIT-A64-SELFTEST: %s %-8s %s (%d operations, then loads and stores, then the operations without mffs; fpscr %08x/%08x, cr %08x/%08x)\n",
							set_name, modes[m].name, ok ? "ok" : "FAILED", n_ops, end_fpscr[0], end_fpscr[1], end_cr[0], end_cr[1]);
			}
			fpscr() = saved_fpscr;
		}
	}

	// The vector floating-point instructions' host flags: AltiVec arithmetic
	// sets no FPSCR bit, and the JIT drops what its NEON instructions raise
	// once, at the next point that reads or raises the FPSCR's flags. Each
	// segment clears the FPSCR, mixes vector operations that raise
	// overflow, underflow and divide by zero with scalar ones that raise
	// their own (fdiv by zero through its stub, which calls the
	// interpreter; fadd and fmul in the compiled code), across a helper
	// call (mftb), a block exit (b), a call and return (bl, blr) and a
	// loop (bdnz), then stores the FPSCR. Its
	// exception bits OX, UX, ZX and XX must be those of the scalar
	// operations alone, interpreted and compiled; the compiled leg runs
	// twice, the second time through the chains and the jump cache.
	{
		enum { OX = 0x10000000, UX = 0x08000000, ZX = 0x04000000, XX = 0x02000000 };
		#define FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
		const uint32 V_OX = (4u << 26) | (3 << 21) | (1 << 16) | (0 << 11) | (1 << 6) | 46;	// vmaddfp v3,v1,v1,v0: 3e38 squared
		const uint32 V_UX = (4u << 26) | (3 << 21) | (2 << 16) | (0 << 11) | (2 << 6) | 46;	// vmaddfp v3,v2,v2,v0: 1e-30 squared
		const uint32 V_ZX = (4u << 26) | (3 << 21) | (0 << 11) | 266;							// vrefp v3,v0: 1 / 0
		const uint32 S_ZX = FA(63, 18, 5, 1, 2, 0);	// fdiv f5,f1,f2: 1 / 0
		const uint32 S_XX = FA(63, 21, 5, 1, 3, 0);	// fadd f5,f1,f3: 1 + 1e-30
		const uint32 S_OX = FA(63, 25, 5, 4, 0, 4);	// fmul f5,f4,f4: 1e300 squared
		#undef FA
		enum { CLEAR = 0xfdfefd8e,	// mtfsf 0xff,f31 (f31 = +0)
		       MFTB = 0x7ccc42e6,	// mftb r6
		       B4 = 0x48000004,		// b .+4
		       LI4 = 0x38c00004,	// li r6,4
		       MTCTR = 0x7cc903a6,	// mtctr r6
		       MFFS = 0xfc00048e };	// mffs f0
		static const struct { const char *name; uint32 want; } segs[] = {
			{ "vector, vector, scalar", ZX },
			{ "scalar, vector, vector", OX | XX },
			{ "across mftb", ZX },
			{ "across b", ZX },
			{ "across bl and blr", ZX },
			{ "across bdnz", XX },
			{ "interleaved, then mftb", XX | ZX },
			{ "vector, scalar inexact", XX },
		};
		const int n_segs = sizeof(segs) / sizeof(segs[0]);
		const uint32 code = area + 0x45000, sub = area + 0x45800;
		const uint32 out[3] = { area + 0x46000, area + 0x46800, area + 0x47000 };
		uint32 p = code;
		int seg = 0;
		auto put = [&](uint32 w) { WriteMacInt32(p, w); p += 4; };
		auto check = [&]() { put(MFFS); put(0xd8050000 | (seg++ * 8)); put(CLEAR); };	// stfd f0,seg*8(r5)
		put(0x7d8802a6);	// mflr r12
		put(CLEAR);
		put(V_OX); put(V_UX); put(S_ZX); check();
		put(S_OX); put(V_ZX); put(V_UX); check();
		put(V_OX); put(MFTB); put(S_ZX); check();
		put(V_UX); put(B4); put(S_ZX); check();
		put(V_OX); put(0x48000001 | ((sub - p) & 0x03fffffc)); put(S_ZX); check();	// bl sub
		put(LI4); put(MTCTR);
		const uint32 loop = p;
		put(V_OX); put(V_ZX); put(0x42000000 | ((loop - p) & 0xfffc));	// bdnz loop
		put(S_XX); check();
		put(S_XX); put(V_OX); put(S_ZX); put(V_UX); put(MFTB); check();
		put(V_OX); put(S_XX); check();
		put(0x7d8803a6);	// mtlr r12
		put(BLR);
		WriteMacInt32(sub, V_UX);
		WriteMacInt32(sub + 4, BLR);
		invalidate_cache();

		const powerpc_vr saved_v[5] = { vr(0), vr(1), vr(2), vr(3), vr(4) };
		const uint32 saved_vscr = vscr().get(), saved_fpscr = fpscr();
		static const uint32 v_in[5] = { 0, 0x7f61b1e6, 0x0da24260, 0, 0x3f800000 };	// +0, 3e38, 1e-30, -, 1
		static const uint64 f_in[6] = { 0, 0x3ff0000000000000ULL, 0, 0x39b4484bfeebc2a0ULL, 0x7e37e43c8800759cULL, 0 };	// f1 1, f2 +0, f3 1e-30, f4 1e300
		for (int run = 0; run < 3; run++) {	// interpreted, compiled, compiled again
			for (int r = 0; r < 5; r++)
				for (int w = 0; w < 4; w++)
					vr(r).w[w] = v_in[r];
			for (int i = 0; i < 6; i++)
				fpr_dw(i) = f_in[i];
			fpr_dw(31) = 0;
			vscr().set(0);
			fpscr() = 0;
			Mac_memset(out[run], 0, n_segs * 8);
			gpr(5) = out[run];
			ppc_jit_a64_enabled = run > 0;
			execute_ppc(code);
		}
		ppc_jit_a64_enabled = true;
		for (int s = 0; s < n_segs; s++) {
			uint32 got[3];
			for (int run = 0; run < 3; run++)
				got[run] = ReadMacInt32(out[run] + s * 8 + 4);
			const bool ok = (got[0] & (OX | UX | ZX | XX)) == segs[s].want && got[1] == got[0] && got[2] == got[0];
			fails += !ok;
			runs++;
			fprintf(stderr, "PPC-JIT-A64-SELFTEST: vector flags %-22s %s (fpscr %08x, compiled %08x, again %08x; want %s%s%s%s)\n",
					segs[s].name, ok ? "ok" : "FAILED", got[0], got[1], got[2],
					segs[s].want & OX ? "OX " : "", segs[s].want & UX ? "UX " : "",
					segs[s].want & ZX ? "ZX " : "", segs[s].want & XX ? "XX " : "");
		}
		for (int r = 0; r < 5; r++)
			vr(r) = saved_v[r];
		vscr().set(saved_vscr);
		fpscr() = saved_fpscr;
	}

	memcpy(Mac2HostAddr(area), save, area_size);
	memcpy(Mac2HostAddr(dr_area), dr_save, dr_size);
	free(save); free(dr_save);
	invalidate_cache();
	fprintf(stderr, "PPC-JIT-A64-SELFTEST: %d of %d failed\n", fails, runs);
	return fails;
}
#endif

static uint32 pk_entry = 0;	// pseudo-kernel start address

// The pseudo-kernel's sc and traps may switch contexts, saving the FPSCR
// in one and loading another's whole. The guest's FP status goes into the
// FPSCR first: a record or host flags left by this context's last FP
// operations would otherwise be worked into the next one's FPSCR. The
// host's own flags are dropped after, and the host's rounding mode follows
// the FPSCR loaded, as after an interrupt, and blocks decoded for OE and
// UE clear are dropped if the FPSCR loaded sets either.
static bool pk_syscall(powerpc_cpu *cpu)
{
	cpu->fpscr_sync();
	const bool done = core_hooks::newworld->syscall(cpu->registers());
	cpu->fpscr_discard();
	cpu->host_round_from_fpscr();
	cpu->fp_enables_written();			// (see powerpc_cpu::fp_enables_set)
	return done;
}

/*
 *  SS_ALTIVEC_SELFTEST=1, before the ROM starts: each AltiVec operation
 *  runs with distinct registers, then with its destination shared with a
 *  source (vD = vA, vD = vB, vD = vC, vD = vA = vB), on the same values.
 *  The processor reads all of an instruction's sources before it writes
 *  vD, so both runs must store the same bytes and leave the same VSCR.
 *  vmrghw v3,v3,v4 is also checked against fixed figures, and so is a
 *  sequence under VSCR[NJ]: a VR written by vaddfp, then by vor with
 *  denormals, must be flushed again when vcmpgtfp reads it (the JIT keeps
 *  track of the VRs it has flushed within a block), and so is a sequence
 *  that sets NJ with mtvscr between vaddfp and vcmpgtfp, then reads it
 *  back with mfvscr. vctsxs and vctuxs are also checked against fixed
 *  figures at their saturation bounds, for vD and VSCR[SAT]; the one-source
 *  floating-point forms over a table of values, in each mode of FPSCR[RN];
 *  and the arithmetic, vrefp, vcfsx and vcfux, in each mode of RN, against
 *  figures rounded to nearest, alone and in a sequence with integer,
 *  memory and branch instructions (one block, with the JIT). Each routine
 *  is the operation alone, then blr, so
 *  that with the JIT on it starts a block and is compiled if the JIT can
 *  compile it (the sequences are one block each); the registers are set
 *  and read here. With the JIT on, every run is made interpreted, then
 *  compiled, and the compiled run with distinct registers must give the
 *  interpreted one's vD and VSCR. Of the three sets of values, the third
 *  has every element of vA in range for the packs and the saturating
 *  forms and only some of vB's out of range, so that SAT must come from
 *  vB alone, and vB's bytes differ, for vsl and vsr. One line per
 *  operation on standard error; the emulator then exits, with status 1 if
 *  any check failed.
 */
static void altivec_self_test_text(char *s, const uint8 *v)
{
	for (int i = 0; i < 16; i += 4)
		sprintf(s + i / 4 * 9, "%02x%02x%02x%02x%s", v[i], v[i + 1], v[i + 2], v[i + 3], i < 12 ? " " : "");
}

int sheepshaver_cpu::altivec_self_test()
{
	enum { A = 1, B = 2, C = 4 };		// The register operands an operation has
	#define AV_VX(xo) ((4u << 26) | (xo))
	#define AV_VXI(xo, imm) ((4u << 26) | ((imm) << 16) | (xo))
	#define AV_SLDOI(sh) ((4u << 26) | ((sh) << 6) | 44)
	static const struct { const char *name; uint32 op; int regs; } ops[] = {
		// Merges
		{ "vmrghb", AV_VX(12), A|B }, { "vmrghh", AV_VX(76), A|B }, { "vmrghw", AV_VX(140), A|B },
		{ "vmrglb", AV_VX(268), A|B }, { "vmrglh", AV_VX(332), A|B }, { "vmrglw", AV_VX(396), A|B },
		// Packs
		{ "vpkuhum", AV_VX(14), A|B }, { "vpkuwum", AV_VX(78), A|B }, { "vpkuhus", AV_VX(142), A|B },
		{ "vpkuwus", AV_VX(206), A|B }, { "vpkshus", AV_VX(270), A|B }, { "vpkswus", AV_VX(334), A|B },
		{ "vpkshss", AV_VX(398), A|B }, { "vpkswss", AV_VX(462), A|B }, { "vpkpx", AV_VX(782), A|B },
		// Unpacks
		{ "vupkhsb", AV_VX(526), B }, { "vupkhsh", AV_VX(590), B }, { "vupklsb", AV_VX(654), B },
		{ "vupklsh", AV_VX(718), B }, { "vupkhpx", AV_VX(846), B }, { "vupklpx", AV_VX(974), B },
		// Permute and shifts
		{ "vperm", AV_VX(43), A|B|C },
		{ "vsldoi 0", AV_SLDOI(0), A|B }, { "vsldoi 1", AV_SLDOI(1), A|B }, { "vsldoi 4", AV_SLDOI(4), A|B },
		{ "vsldoi 8", AV_SLDOI(8), A|B }, { "vsldoi 13", AV_SLDOI(13), A|B }, { "vsldoi 15", AV_SLDOI(15), A|B },
		{ "vslo", AV_VX(1036), A|B }, { "vsro", AV_VX(1100), A|B }, { "vsl", AV_VX(452), A|B }, { "vsr", AV_VX(708), A|B },
		// Sums
		{ "vsumsws", AV_VX(1928), A|B }, { "vsum2sws", AV_VX(1672), A|B }, { "vsum4sbs", AV_VX(1800), A|B },
		{ "vsum4ubs", AV_VX(1544), A|B }, { "vsum4shs", AV_VX(1608), A|B },
		// The multiplies and multiply-sums not among those below
		{ "vmuloub", AV_VX(8), A|B }, { "vmulouh", AV_VX(72), A|B }, { "vmulosb", AV_VX(264), A|B },
		{ "vmuleuh", AV_VX(584), A|B }, { "vmulesb", AV_VX(776), A|B }, { "vmulesh", AV_VX(840), A|B },
		{ "vmhaddshs", AV_VX(32), A|B|C }, { "vmsummbm", AV_VX(37), A|B|C }, { "vmsumuhm", AV_VX(38), A|B|C },
		{ "vmsumuhs", AV_VX(39), A|B|C }, { "vmsumshm", AV_VX(40), A|B|C },
		// Splats
		{ "vspltb", AV_VXI(524, 5), B }, { "vsplth", AV_VXI(588, 3), B }, { "vspltw", AV_VXI(652, 1), B },
		// Element by element: some of each kind
		{ "vaddubm", AV_VX(0), A|B }, { "vadduhs", AV_VX(576), A|B }, { "vsubsws", AV_VX(1920), A|B },
		{ "vavgsh", AV_VX(1346), A|B }, { "vmaxsw", AV_VX(386), A|B }, { "vrlw", AV_VX(132), A|B },
		{ "vslw", AV_VX(388), A|B }, { "vcmpequb", AV_VX(6), A|B }, { "vand", AV_VX(1028), A|B },
		{ "vnor", AV_VX(1284), A|B }, { "vaddfp", AV_VX(10), A|B }, { "vrefp", AV_VX(266), B },
		{ "vctsxs", AV_VXI(970, 3), B }, { "vmuleub", AV_VX(520), A|B }, { "vmulosh", AV_VX(328), A|B },
		{ "vsel", AV_VX(42), A|B|C }, { "vmsumubm", AV_VX(36), A|B|C }, { "vmsumshs", AV_VX(41), A|B|C },
		{ "vmhraddshs", AV_VX(33), A|B|C }, { "vmaddfp", AV_VX(46), A|B|C }, { "vmladduhm", AV_VX(34), A|B|C },
		{ "vaddubs", AV_VX(512), A|B }, { "vaddsbs", AV_VX(768), A|B }, { "vaddsws", AV_VX(896), A|B },
		{ "vsububs", AV_VX(1536), A|B }, { "vsubshs", AV_VX(1856), A|B }, { "vrlb", AV_VX(4), A|B },
		{ "vsrh", AV_VX(580), A|B }, { "vsrab", AV_VX(772), A|B }, { "vsraw", AV_VX(900), A|B },
		// The other one-source floating-point forms
		{ "vrsqrtefp", AV_VX(330), B }, { "vexptefp", AV_VX(394), B }, { "vlogefp", AV_VX(458), B },
		{ "vrfin", AV_VX(522), B }, { "vrfiz", AV_VX(586), B }, { "vrfip", AV_VX(650), B }, { "vrfim", AV_VX(714), B },
	};
	#undef AV_VX
	#undef AV_VXI
	#undef AV_SLDOI
	const int n_ops = sizeof(ops) / sizeof(ops[0]);

	// Registers: vA = v3, vB = v4, vC = v6, and vD = v5 when distinct
	static const struct { const char *name; int d, a, b, c, needs; } shapes[] = {
		{ "distinct", 5, 3, 4, 6, 0 },
		{ "vD=vA", 3, 3, 4, 6, A },
		{ "vD=vB", 4, 3, 4, 6, B },
		{ "vD=vC", 6, 3, 4, 6, C },
		{ "vD=vA=vB", 3, 3, 3, 6, A|B },
	};
	const int n_shapes = sizeof(shapes) / sizeof(shapes[0]);

	// Three sets of vA, vB, vC and vD's old value
	enum { n_sets = 3 };
	static const uint8 in[n_sets][4][16] = {
		{	// Counting bytes; as vperm's control, it reads both sources backwards
			{ 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f },
			{ 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f },
			{ 0x0f, 0x1e, 0x0d, 0x1c, 0x0b, 0x1a, 0x09, 0x18, 0x07, 0x16, 0x05, 0x14, 0x03, 0x12, 0x01, 0x10 },
			{ 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5 },
		},
		{	// High bits set, so that the saturating forms saturate, and
			// vperm's control has bits it must ignore
			{ 0x80, 0x00, 0x7f, 0xff, 0x00, 0x00, 0x01, 0x00, 0xff, 0xff, 0x80, 0x00, 0x12, 0x34, 0x56, 0x78 },
			{ 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x7f, 0xff, 0x80, 0x00, 0x00, 0x00, 0xfe, 0xdc, 0xba, 0x68 },
			{ 0xff, 0xe0, 0x4d, 0xbc, 0x2b, 0xfa, 0x09, 0xd8, 0x67, 0xf6, 0x25, 0x94, 0xe3, 0x52, 0xa1, 0x30 },
			{ 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a },
		},
		{	// vA's halfwords and words all fit a signed byte; of vB's,
			// halfwords 0x0100 and 0xffff and words -2 and 0x0001002b do
			// not, and its last byte holds a shift of 3 bits (vsl) and 5
			// bytes (vslo) that its first and thirteenth do not
			{ 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00, 0x56, 0x00, 0x00, 0x00, 0x78 },
			{ 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x05, 0xff, 0xff, 0xff, 0xfe, 0x00, 0x01, 0x00, 0x2b },
			{ 0x1f, 0x03, 0x10, 0x0e, 0x07, 0x18, 0x00, 0x15, 0x09, 0x1c, 0x02, 0x11, 0x0b, 0x14, 0x06, 0x1d },
			{ 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3, 0xc3 },
		},
	};
	// vmrghw v3,v3,v4 on the first set
	static const uint8 vmrghw_v3_v3_v4[16] = {
		0x00, 0x01, 0x02, 0x03, 0x10, 0x11, 0x12, 0x13, 0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17
	};

	// Each operation and shape gets its own routine: the operation, then blr
	const uint32 area = RAMBase + 0x100000, area_size = 0x4000;
	const uint32 data = area, out = area + 0x100, code = area + 0x1000, blob = 0x10;
	uint8 *save = (uint8 *)malloc(area_size);
	memcpy(save, Mac2HostAddr(area), area_size);
	// The interpreted runs' vD and VSCR with distinct registers, for the
	// compiled ones
	uint8 *interp_res = (uint8 *)malloc(n_ops * n_sets * 16);
	uint32 *interp_vscr = (uint32 *)malloc(n_ops * n_sets * sizeof(uint32));
	for (int s = 0; s < n_sets; s++)
		for (int k = 0; k < 4; k++)
			Host2Mac_memcpy(data + s * 0x40 + k * 0x10, in[s][k], 16);
	for (int i = 0; i < n_ops; i++) {
		for (int j = 0; j < n_shapes; j++) {
			uint32 p = code + (i * n_shapes + j) * blob;
			const int d = shapes[j].d;
			uint32 op = ops[i].op | (d << 21);
			if (ops[i].regs & A) op |= shapes[j].a << 16;
			if (ops[i].regs & B) op |= shapes[j].b << 11;
			if (ops[i].regs & C) op |= shapes[j].c << 6;
			WriteMacInt32(p, op); p += 4;
			WriteMacInt32(p, 0x4e800020);			// blr
		}
	}
	// The NJ sequence, and what it must give: of a denormal of each sign,
	// the largest denormal and 1.0, only 1.0 is above zero
	static const uint32 nj_seq[] = {
		0x10a3200a,		// vaddfp v5,v3,v4
		0x10a63484,		// vor v5,v6,v6
		0x10e54ac6,		// vcmpgtfp v7,v5,v9
		0x4e800020,		// blr
	};
	static const uint32 nj_v6[4] = { 0x00000001, 0x80000001, 0x007fffff, 0x3f800000 };
	static const uint32 nj_want[4] = { 0, 0, 0, 0xffffffff };
	const uint32 nj_code = area + 0x3000;
	for (int k = 0; k < 4; k++)
		WriteMacInt32(nj_code + 4 * k, nj_seq[k]);
	// The mtvscr sequence: vaddfp with NJ off keeps the same values in v5,
	// mtvscr sets NJ, so vcmpgtfp must flush v5 and give nj_want; mfvscr
	// reads the new VSCR back. vB's other words are all ones.
	static const uint32 mt_seq[] = {
		0x10a3200a,		// vaddfp v5,v3,v4
		0x10005644,		// mtvscr v10
		0x10e54ac6,		// vcmpgtfp v7,v5,v9
		0x11000604,		// mfvscr v8
		0x4e800020,		// blr
	};
	const uint32 mt_code = area + 0x3100;
	for (int k = 0; k < 5; k++)
		WriteMacInt32(mt_code + 4 * k, mt_seq[k]);
	// The conversions to fixed point at their bounds: one lane of vB holds
	// b, the others 0. The product b * 2^UIMM, rounded toward zero, is
	// clamped and sets SAT; a NaN gives 0 and leaves SAT (AltiVec PEM,
	// pp. 6-65, 6-66; 3.2.4.1, p. 3-13).
	static const struct { uint8 u, uimm; uint32 b, d; uint8 sat; } cvt[] = {
		{ 0,  0, 0x4f000000, 0x7fffffff, 1 },		// vctsxs: 2^31
		{ 0,  0, 0x4effffff, 0x7fffff80, 0 },		// just below it
		{ 0,  0, 0xcf000000, 0x80000000, 0 },		// -2^31
		{ 0,  0, 0xcf000001, 0x80000000, 1 },		// just below it
		{ 0,  5, 0x4c800000, 0x7fffffff, 1 },		// 2^26, scaled by 2^5
		{ 0,  5, 0x4c7fffff, 0x7fffff80, 0 },
		{ 0, 31, 0x3f800000, 0x7fffffff, 1 },		// 1.0, scaled by 2^31
		{ 0, 31, 0xbf800000, 0x80000000, 0 },
		{ 0,  0, 0x7fc00000, 0x00000000, 0 },		// NaN
		{ 0,  0, 0xff800000, 0x80000000, 1 },		// -infinity
		{ 0, 31, 0x7f7fffff, 0x7fffffff, 1 },		// a product past single precision
		{ 1,  0, 0x4f800000, 0xffffffff, 1 },		// vctuxs: 2^32
		{ 1,  0, 0x4f7fffff, 0xffffff00, 0 },		// just below it
		{ 1,  0, 0xbf800000, 0x00000000, 1 },		// -1.0
		{ 1,  0, 0xbf7fffff, 0x00000000, 0 },		// just above it: rounds to 0
		{ 1,  1, 0xbf000000, 0x00000000, 1 },		// -0.5, scaled by 2
		{ 1,  1, 0xbeffffff, 0x00000000, 0 },
		{ 1, 31, 0x40000000, 0xffffffff, 1 },		// 2.0, scaled by 2^31
		{ 1, 31, 0x3fffffff, 0xffffff00, 0 },
		{ 1,  0, 0xffc00000, 0x00000000, 0 },		// NaN
		{ 1,  0, 0x7f800000, 0xffffffff, 1 },		// infinity
		{ 1, 31, 0xff7fffff, 0x00000000, 1 },
	};
	const int n_cvt = sizeof(cvt) / sizeof(cvt[0]);
	const uint32 cvt_code = area + 0x3200;
	for (int k = 0; k < n_cvt; k++) {
		WriteMacInt32(cvt_code + 8 * k, (4u << 26) | (5 << 21) | (cvt[k].uimm << 16) | (4 << 11) | (cvt[k].u ? 906 : 970));
		WriteMacInt32(cvt_code + 8 * k + 4, 0x4e800020);		// blr
	}
	// The one-source floating-point forms over a table of values and
	// pseudo-random words, four at a time in vB, with NJ off and on and in
	// each mode of FPSCR[RN]: the
	// compiled results must equal the interpreted ones bit for bit, and in
	// every mode both must give the results of round to nearest, the one
	// mode AltiVec has (3.2.3, p. 3-12), and the manual's figures where those
	// are exact: an SNaN made quiet and a
	// NaN kept (3.2.4.1, p. 3-12); the estimates' zeros, infinities and
	// default NaNs (pp. 6-68, 6-70, 6-124, 6-132) and their values at powers
	// of two; and the roundings to an integer (pp. 6-125 to 6-128).
	static const struct { const char *name; uint32 xo; } vfp1_ops[] = {
		{ "vrefp", 266 }, { "vrsqrtefp", 330 }, { "vexptefp", 394 }, { "vlogefp", 458 },
		{ "vrfin", 522 }, { "vrfiz", 586 }, { "vrfip", 650 }, { "vrfim", 714 },
	};
	const int n_vfp1_ops = sizeof(vfp1_ops) / sizeof(vfp1_ops[0]);
	static const uint32 vfp1_in[] = {
		0x00000000, 0x80000000, 0x7f800000, 0xff800000,		// +-0, +-infinity
		0x7fc12345, 0x7f812345, 0xffc00001, 0xff800001,		// quiet and signalling NaNs
		0x00000001, 0x80000001, 0x007fffff, 0x807fffff,		// the least and greatest denormals
		0x000116c2, 0x00800000, 0x80800000, 0x3f800000,		// a denormal, +-the least normal, 1.0
		0xbf800000, 0x3f000000, 0xbf000000, 0x3fc00000,		// -1.0, +-0.5, 1.5
		0x40200000, 0xc0200000, 0x7f7fffff, 0xff7fffff,		// +-2.5, +-the greatest
		0x7e800000, 0x7f000000, 0xc3020000, 0x43000000,		// 2^126, 2^127, -130.0, 128.0
		0x3e99999a, 0xbe99999a, 0x406ccccd, 0xc06ccccd,		// +-0.3, +-3.7
		0x3effffff, 0x3f7fffff, 0x4affffff, 0x4b000000,		// below 0.5, below 1.0, 2^23 - 0.5, 2^23
		0x3e800000, 0x40000000, 0xc0000000, 0x40800000,		// 0.25, +-2.0, 4.0
	};
	// Then pseudo-random words, a quarter of them anywhere, a quarter of
	// magnitude 2^-7 to 2^32 (fractions to round), a quarter denormal or
	// just above, a quarter near the greatest (reciprocals denormal)
	const int n_vfp1_fixed = sizeof(vfp1_in) / sizeof(vfp1_in[0]) / 4;
	const int n_vfp1_groups = n_vfp1_fixed + 64;
	uint32 *vfp1_vals = (uint32 *)malloc(n_vfp1_groups * 4 * sizeof(uint32));
	memcpy(vfp1_vals, vfp1_in, sizeof(vfp1_in));
	uint32 x = 0x2545f491;
	for (int k = n_vfp1_fixed * 4; k < n_vfp1_groups * 4; k++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;		// xorshift32
		uint32 w = x;
		static const uint32 e0[4] = { 0, 120, 0, 250 }, ne[4] = { 256, 40, 3, 5 };
		if (k & 3)		// the lane: anywhere, fractions, tiny, huge
			w = (w & 0x807fffff) | ((e0[k & 3] + ((w >> 23) & 0xff) % ne[k & 3]) << 23);
		vfp1_vals[k] = w;
	}
	// The exact figures, for NJ off (0), on (1) or both (2); a NaN source
	// is checked by rule
	static const struct { uint8 op, nj; uint32 b, d; } vfp1_want[] = {
		// vrefp
		{ 0, 2, 0x00000000, 0x7f800000 }, { 0, 2, 0x80000000, 0xff800000 },
		{ 0, 2, 0x7f800000, 0x00000000 }, { 0, 2, 0xff800000, 0x80000000 },
		{ 0, 2, 0x3f800000, 0x3f800000 }, { 0, 2, 0xbf800000, 0xbf800000 },
		{ 0, 2, 0x3f000000, 0x40000000 }, { 0, 2, 0x40000000, 0x3f000000 },
		{ 0, 2, 0x40800000, 0x3e800000 }, { 0, 2, 0x7e800000, 0x00800000 },
		{ 0, 0, 0x7f000000, 0x00400000 }, { 0, 1, 0x7f000000, 0x00000000 },		// 2^-127, a denormal
		{ 0, 1, 0x00000001, 0x7f800000 }, { 0, 1, 0x80000001, 0xff800000 },
		// vrsqrtefp
		{ 1, 2, 0x00000000, 0x7f800000 }, { 1, 2, 0x80000000, 0xff800000 },
		{ 1, 2, 0x7f800000, 0x00000000 }, { 1, 2, 0xff800000, 0x7fc00000 },
		{ 1, 2, 0xbf800000, 0x7fc00000 }, { 1, 2, 0x3f800000, 0x3f800000 },
		{ 1, 2, 0x40800000, 0x3f000000 }, { 1, 2, 0x3e800000, 0x40000000 },
		{ 1, 0, 0x80000001, 0x7fc00000 }, { 1, 1, 0x80000001, 0xff800000 },
		{ 1, 1, 0x00000001, 0x7f800000 },
		// vexptefp
		{ 2, 2, 0x00000000, 0x3f800000 }, { 2, 2, 0x80000000, 0x3f800000 },
		{ 2, 2, 0x7f800000, 0x7f800000 }, { 2, 2, 0xff800000, 0x00000000 },
		{ 2, 2, 0x3f800000, 0x40000000 }, { 2, 2, 0xbf800000, 0x3f000000 },
		{ 2, 2, 0x40000000, 0x40800000 }, { 2, 2, 0xc0000000, 0x3e800000 },
		{ 2, 1, 0xc3020000, 0x00000000 },										// 2^-130, flushed
		// vlogefp
		{ 3, 2, 0x3f800000, 0x00000000 }, { 3, 2, 0x40000000, 0x3f800000 },
		{ 3, 2, 0x3f000000, 0xbf800000 }, { 3, 2, 0x40800000, 0x40000000 },
		{ 3, 2, 0x3e800000, 0xc0000000 }, { 3, 2, 0x7f000000, 0x42fe0000 },
		{ 3, 2, 0x00800000, 0xc2fc0000 }, { 3, 2, 0x00000000, 0xff800000 },
		{ 3, 2, 0x80000000, 0xff800000 }, { 3, 2, 0x7f800000, 0x7f800000 },
		{ 3, 2, 0xff800000, 0x7fc00000 }, { 3, 2, 0xbf800000, 0x7fc00000 },
		{ 3, 0, 0x00000001, 0xc3150000 }, { 3, 1, 0x00000001, 0xff800000 },		// -149, or -infinity
		{ 3, 0, 0x80000001, 0x7fc00000 }, { 3, 1, 0x80000001, 0xff800000 },
		// vrfin: to nearest, ties to even
		{ 4, 2, 0x40200000, 0x40000000 }, { 4, 2, 0xc0200000, 0xc0000000 },
		{ 4, 2, 0x3fc00000, 0x40000000 }, { 4, 2, 0x3f000000, 0x00000000 },
		{ 4, 2, 0xbf000000, 0x80000000 }, { 4, 2, 0xbe99999a, 0x80000000 },
		{ 4, 2, 0x406ccccd, 0x40800000 }, { 4, 2, 0xc06ccccd, 0xc0800000 },
		{ 4, 2, 0x3effffff, 0x00000000 }, { 4, 2, 0x3f7fffff, 0x3f800000 },
		{ 4, 2, 0x4affffff, 0x4b000000 }, { 4, 2, 0x7f7fffff, 0x7f7fffff },
		{ 4, 2, 0x00000001, 0x00000000 }, { 4, 2, 0x80000001, 0x80000000 },
		{ 4, 2, 0x80000000, 0x80000000 }, { 4, 2, 0x7f800000, 0x7f800000 },
		// vrfiz
		{ 5, 2, 0x406ccccd, 0x40400000 }, { 5, 2, 0xc06ccccd, 0xc0400000 },
		{ 5, 2, 0xbe99999a, 0x80000000 }, { 5, 2, 0x3f7fffff, 0x00000000 },
		{ 5, 2, 0x4affffff, 0x4afffffe }, { 5, 2, 0x80000001, 0x80000000 },
		{ 5, 2, 0x00000000, 0x00000000 }, { 5, 2, 0xff800000, 0xff800000 },
		// vrfip
		{ 6, 2, 0x3e99999a, 0x3f800000 }, { 6, 2, 0xbe99999a, 0x80000000 },
		{ 6, 2, 0x406ccccd, 0x40800000 }, { 6, 2, 0xc06ccccd, 0xc0400000 },
		{ 6, 2, 0x40200000, 0x40400000 }, { 6, 2, 0x4affffff, 0x4b000000 },
		{ 6, 0, 0x00000001, 0x3f800000 }, { 6, 1, 0x00000001, 0x00000000 },
		{ 6, 2, 0x80000001, 0x80000000 }, { 6, 2, 0x80000000, 0x80000000 },
		{ 6, 2, 0xff800000, 0xff800000 },
		// vrfim
		{ 7, 2, 0x3e99999a, 0x00000000 }, { 7, 2, 0xbe99999a, 0xbf800000 },
		{ 7, 2, 0x406ccccd, 0x40400000 }, { 7, 2, 0xc06ccccd, 0xc0800000 },
		{ 7, 2, 0xc0200000, 0xc0400000 }, { 7, 2, 0x4affffff, 0x4afffffe },
		{ 7, 0, 0x80000001, 0xbf800000 }, { 7, 1, 0x80000001, 0x80000000 },
		{ 7, 2, 0x00000001, 0x00000000 }, { 7, 2, 0x80000000, 0x80000000 },
		{ 7, 2, 0x7f800000, 0x7f800000 },
	};
	const int n_vfp1_want = sizeof(vfp1_want) / sizeof(vfp1_want[0]);
	static const int vfp1_round[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };	// by FPSCR[RN]
	const uint32 vfp1_code = area + 0x3400;
	for (int k = 0; k < n_vfp1_ops; k++) {
		WriteMacInt32(vfp1_code + 8 * k, (4u << 26) | (5 << 21) | (4 << 11) | vfp1_ops[k].xo);
		WriteMacInt32(vfp1_code + 8 * k + 4, 0x4e800020);		// blr
	}
	// The operations that round, in each mode of FPSCR[RN], which the host's
	// rounding mode follows for the scalar instructions: AltiVec rounds to
	// nearest whatever RN says (3.2.3, p. 3-12), and so do vcfsx and vcfux
	// (pp. 6-49, 6-50). In each, every other mode would round some lane
	// differently; the figures are the exact results rounded to nearest, ties
	// to even. vA = v3, vB = v4, vC = v6, vD = v5; vmaddfp is vA * vC + vB.
	#define AV_RN(xo, a, c) ((4u << 26) | (5 << 21) | ((a) << 16) | (4 << 11) | ((c) << 6) | (xo))
	static const struct { const char *name; uint32 op; uint32 a[4], b[4], c[4], d[4]; } rn_ops[] = {
		{ "vaddfp", AV_RN(10, 3, 0),
		  { 0x3f800000, 0x3f800000, 0xbf800000, 0xbf800000 }, { 0x33c00000, 0x33000000, 0xb3c00000, 0xb3000000 }, {},
		  { 0x3f800001, 0x3f800000, 0xbf800001, 0xbf800000 } },	// 1 + 1.5 or 0.5 units of the last place below
		{ "vsubfp", AV_RN(74, 3, 0),
		  { 0x3f800000, 0x3f800000, 0xbf800000, 0xbf800000 }, { 0x33c00000, 0x33000000, 0xb3c00000, 0xb3000000 }, {},
		  { 0x3f7ffffe, 0x3f800000, 0xbf7ffffe, 0xbf800000 } },	// the second and fourth are ties
		{ "vmaddfp", AV_RN(46, 3, 6),
		  { 0x3f800801, 0x3f800001, 0xbf800801, 0xbf800001 }, { 0x00000000, 0x34000000, 0x00000000, 0xb4000000 },
		  { 0x3f800801, 0x3f800001, 0x3f800801, 0x3f800001 }, { 0x3f801003, 0x3f800003, 0xbf801003, 0xbf800003 } },
		{ "vnmsubfp", AV_RN(47, 3, 6),
		  { 0x3f800801, 0x3f800001, 0xbf800801, 0xbf800001 }, { 0x00000000, 0x34000000, 0x00000000, 0xb4000000 },
		  { 0x3f800801, 0x3f800001, 0x3f800801, 0x3f800001 }, { 0xbf801003, 0xbf800001, 0x3f801003, 0x3f800001 } },
		{ "vrefp", AV_RN(266, 0, 0),
		  {}, { 0x40400000, 0x41300000, 0xc0400000, 0xc1300000 }, {},
		  { 0x3eaaaaab, 0x3dba2e8c, 0xbeaaaaab, 0xbdba2e8c } },	// 1/3, 1/11, -1/3, -1/11
		{ "vcfsx 4", AV_RN(842, 4, 0),
		  {}, { 0x02000003, 0x02000001, 0xfdfffffd, 0xfdffffff }, {},
		  { 0x4a000001, 0x4a000000, 0xca000001, 0xca000000 } },
		{ "vcfux 0", AV_RN(778, 0, 0),
		  {}, { 0xffffffff, 0x80000001, 0xfffffe80, 0x7fffffbf }, {},
		  { 0x4f800000, 0x4f000000, 0x4f7ffffe, 0x4effffff } },
	};
	#undef AV_RN
	const int n_rn_ops = sizeof(rn_ops) / sizeof(rn_ops[0]);
	const uint32 rn_code = area + 0x3500;
	for (int k = 0; k < n_rn_ops; k++) {
		WriteMacInt32(rn_code + 8 * k, rn_ops[k].op);
		WriteMacInt32(rn_code + 8 * k + 4, 0x4e800020);		// blr
	}
	// The same in one block, under NJ, so that compiled code takes the path
	// for RN between other instructions and goes on: CR0 set before it and
	// branched on after, a store and a load through guest memory, and
	// vmaddfp reading what vaddfp and vcfsx wrote. vaddfp's third lane is
	// flushed to zero. In every mode of RN: r6 = r8 = -1, r9 = 1 (blt taken)
	// and CR0 LT; the vectors, rounded to nearest, are below.
	static const uint32 rn_seq[] = {
		0x7cc42a15,		// add. r6,r4,r5
		0x10a3200a,		// vaddfp v5,v3,v4
		0x10e4434a,		// vcfsx v7,v8,4
		0x90c70000,		// stw r6,0(r7)
		0x81070000,		// lwz r8,0(r7)
		0x112539ae,		// vmaddfp v9,v5,v6,v7
		0x4180000c,		// blt +12
		0x39200000,		// li r9,0
		0x4e800020,		// blr
		0x39200001,		// li r9,1
		0x4e800020,		// blr
	};
	static const uint32 rn_seq_v3[4] = { 0x3f800000, 0xbf800000, 0x00000001, 0x3f800000 };
	static const uint32 rn_seq_v4[4] = { 0x33c00000, 0xb3c00000, 0x00000001, 0x33000000 };
	static const uint32 rn_seq_v8[4] = { 0x02000003, 0xfdfffffd, 0x00000010, 0x00000000 };
	static const uint32 rn_seq_want[3][4] = {
		{ 0x3f800001, 0xbf800001, 0x00000000, 0x3f800000 },		// v5
		{ 0x4a000001, 0xca000001, 0x3f800000, 0x00000000 },		// v7
		{ 0x4a000005, 0xca000005, 0x3f800000, 0x3f800000 },		// v9 = v5 * 1.0 + v7
	};
	const uint32 rn_seq_code = area + 0x3600;
	for (int k = 0; k < (int)(sizeof(rn_seq) / sizeof(rn_seq[0])); k++)
		WriteMacInt32(rn_seq_code + 4 * k, rn_seq[k]);
	// RN changed to round toward zero between two vaddfp, by mtfsf in the
	// block (compiled, so the second tests RN again) and by mtfsfi (not
	// compiled: it ends the block, and b starts the next at the second
	// vaddfp). Both sums round to nearest, from each mode at the start.
	static const uint32 rn_mt[2][5] = {
		{ 0x10a3200a,		// vaddfp v5,v3,v4
		  0xfc020d8e,		// mtfsf 0x01,f1: field 7 from f1, RN = 1
		  0x10e3200a,		// vaddfp v7,v3,v4
		  0x4e800020,		// blr
		  0x4e800020 },
		{ 0x10a3200a,		// vaddfp v5,v3,v4
		  0xff80110c,		// mtfsfi 7,1: RN = 1
		  0x48000004,		// b +4
		  0x10e3200a,		// vaddfp v7,v3,v4
		  0x4e800020 },		// blr
	};
	static const char *const rn_mt_names[2] = { "mtfsf", "mtfsfi" };
	static const uint32 rn_mt_v3[4] = { 0x3f800000, 0x3f800000, 0xbf800000, 0xbf800000 };
	static const uint32 rn_mt_v4[4] = { 0x33c00000, 0x33000000, 0xb3c00000, 0xb3000000 };
	static const uint32 rn_mt_want[4] = { 0x3f800001, 0x3f800000, 0xbf800001, 0xbf800000 };
	const uint32 rn_mt_code = area + 0x3700;
	for (int t = 0; t < 2; t++)
		for (int k = 0; k < 5; k++)
			WriteMacInt32(rn_mt_code + 0x80 * t + 4 * k, rn_mt[t][k]);
	// The interpreted runs' vD and VSCR: per operation, rounding mode, NJ
	// and group
	uint32 *vfp1_res = (uint32 *)malloc(n_vfp1_ops * 4 * 2 * n_vfp1_groups * 5 * sizeof(uint32));
	invalidate_cache();

	powerpc_vr saved_vr[4];
	for (int k = 0; k < 4; k++)
		saved_vr[k] = vr(3 + k);
	const powerpc_vr saved_v0 = vr(0), saved_v7 = vr(7), saved_v8 = vr(8), saved_v9 = vr(9), saved_v10 = vr(10);
	const uint64 saved_f1 = fpr_dw(1);
	const uint32 saved_vscr = vscr().get(), saved_fpscr = fpscr();
	const uint32 saved_cr = cr().get(), saved_xer = xer().get();
	uint32 saved_gpr[6];
	for (int k = 0; k < 6; k++)
		saved_gpr[k] = gpr(4 + k);
#if PPC_A64_JIT
	const bool jit_on = ppc_jit_a64_enabled;
#else
	const bool jit_on = false;
#endif
	static const char *const leg_names[] = { "interpreted", "compiled" };

	int fails = 0, checks = 0;
	for (int leg = 0; leg < (jit_on ? 2 : 1); leg++) {
#if PPC_A64_JIT
		ppc_jit_a64_enabled = leg == 1;
#endif
		for (int i = 0; i < n_ops; i++) {
			int bad_shapes = 0;
			bool differs = false;
			char detail[200] = "", differs_detail[160] = "";
			for (int s = 0; s < n_sets; s++) {
				// Run 0: distinct registers; run 1: the same, with vB = vA's
				// value (the reference for vD=vA=vB); then the shared ones
				uint8 res[2 + 4][16];
				uint32 res_vscr[2 + 4];
				for (int r = 0; r < 2 + n_shapes - 1; r++) {
					const int j = r < 2 ? 0 : r - 1;
					if ((ops[i].regs & shapes[j].needs) != shapes[j].needs)
						continue;
					if (r == 1 && (ops[i].regs & (A|B)) != (A|B))
						continue;
					const bool same_ab = r == 1 || shapes[j].a == shapes[j].b;
					// v3 = vA, v4 = vB, v6 = vC, v5 = vD's old value; as lvx
					// would load them
					for (int k = 0; k < 4; k++) {
						const uint32 src = data + s * 0x40 + (k == 1 && same_ab ? 0 : k * 0x10);
						const int reg = k == 2 ? 6 : k == 3 ? 5 : 3 + k;
						for (int w = 0; w < 4; w++)
							vr(reg).w[w] = ReadMacInt32(src + w * 4);
					}
					vscr().set(0);
					execute_ppc(code + (i * n_shapes + j) * blob);
					// Store vD as stvx would
					for (int w = 0; w < 4; w++)
						WriteMacInt32(out + w * 4, vr(shapes[j].d).w[w]);
					Mac2Host_memcpy(res[r], out, 16);
					res_vscr[r] = vscr().get();
					if (r == 0) {
						uint8 *const ires = interp_res + (i * n_sets + s) * 16;
						uint32 &ivscr = interp_vscr[i * n_sets + s];
						if (leg == 0) {
							memcpy(ires, res[0], 16);
							ivscr = res_vscr[0];
						} else if (memcmp(res[0], ires, 16) || res_vscr[0] != ivscr) {
							if (!differs) {
								char got[40], want[40];
								altivec_self_test_text(got, res[0]);
								altivec_self_test_text(want, ires);
								snprintf(differs_detail, sizeof(differs_detail), "set %d: %s vscr %08x; interpreted: %s vscr %08x",
										 s + 1, got, res_vscr[0], want, ivscr);
							}
							differs = true;
						}
					}
					if (r < 2)
						continue;
					const int ref = same_ab ? 1 : 0;
					if (memcmp(res[r], res[ref], 16) || res_vscr[r] != res_vscr[ref]) {
						if (!detail[0]) {
							char got[40], want[40];
							altivec_self_test_text(got, res[r]);
							altivec_self_test_text(want, res[ref]);
							snprintf(detail, sizeof(detail), "set %d, %s: %s vscr %08x; distinct: %s vscr %08x",
									 s + 1, shapes[j].name, got, res_vscr[r], want, res_vscr[ref]);
						}
						bad_shapes |= 1 << j;
					}
					if (strcmp(ops[i].name, "vmrghw") == 0 && s == 0 && j == 1) {
						char got[40];
						altivec_self_test_text(got, res[r]);
						const bool ok = memcmp(res[r], vmrghw_v3_v3_v4, 16) == 0 && memcmp(res[0], vmrghw_v3_v3_v4, 16) == 0;
						fails += !ok;
						checks++;
						fprintf(stderr, "PPC-ALTIVEC-SELFTEST: vmrghw v3,v3,v4 %-11s %s (%s)\n",
								leg_names[leg], ok ? "ok" : "FAILED", got);
					}
				}
			}
			fails += bad_shapes != 0 || differs;
			checks++;
			if (differs)
				fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %-10s %-11s FAILED: differs from interpreted (first: %s)\n",
						ops[i].name, leg_names[leg], differs_detail);
			if (bad_shapes) {
				char which[64] = "";
				for (int j = 1; j < n_shapes; j++)
					if (bad_shapes & (1 << j)) {
						strcat(which, " ");
						strcat(which, shapes[j].name);
					}
				fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %-10s %-11s FAILED with%s (first: %s)\n",
						ops[i].name, leg_names[leg], which, detail);
			} else if (!differs)
				fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %-10s %-11s ok\n", ops[i].name, leg_names[leg]);
		}
		for (int w = 0; w < 4; w++) {
			vr(3).w[w] = vr(4).w[w] = 0x3f800000;
			vr(6).w[w] = nj_v6[w];
			vr(7).w[w] = 0x5a5a5a5a;
			vr(9).w[w] = 0;
		}
		vscr().set(0x00010000);		// NJ
		execute_ppc(nj_code);
		bool nj_ok = true;
		char nj_got[40];
		uint8 nj_res[16];
		for (int w = 0; w < 4; w++) {
			nj_ok &= vr(7).w[w] == nj_want[w];
			WriteMacInt32(out + w * 4, vr(7).w[w]);
		}
		Mac2Host_memcpy(nj_res, out, 16);
		altivec_self_test_text(nj_got, nj_res);
		fails += !nj_ok;
		checks++;
		fprintf(stderr, "PPC-ALTIVEC-SELFTEST: NJ sequence %-11s %s (%s)\n", leg_names[leg], nj_ok ? "ok" : "FAILED", nj_got);

		for (int w = 0; w < 4; w++) {
			vr(3).w[w] = nj_v6[w];
			vr(4).w[w] = 0;
			vr(7).w[w] = vr(8).w[w] = 0x5a5a5a5a;
			vr(9).w[w] = 0;
			vr(10).w[w] = w == 3 ? 0x00010000 : 0xffffffff;
		}
		vscr().set(0);
		execute_ppc(mt_code);
		bool mt_ok = vscr().get() == 0x00010000;
		for (int w = 0; w < 4; w++)
			mt_ok &= vr(7).w[w] == nj_want[w] && vr(8).w[w] == (w == 3 ? 0x00010000u : 0u);
		fails += !mt_ok;
		checks++;
		fprintf(stderr, "PPC-ALTIVEC-SELFTEST: mtvscr sequence %-11s %s (v7 %08x %08x %08x %08x, v8 %08x %08x %08x %08x)\n",
				leg_names[leg], mt_ok ? "ok" : "FAILED", vr(7).w[0], vr(7).w[1], vr(7).w[2], vr(7).w[3],
				vr(8).w[0], vr(8).w[1], vr(8).w[2], vr(8).w[3]);

		// The conversions' bounds, b in each lane in turn, NJ off and on
		int cvt_bad = 0;
		char cvt_detail[120] = "";
		for (int k = 0; k < n_cvt; k++)
			for (int nj = 0; nj < 2; nj++) {
				const int lane = k % 4;
				for (int w = 0; w < 4; w++) {
					vr(4).w[w] = w == lane ? cvt[k].b : 0;
					vr(5).w[w] = 0x5a5a5a5a;
				}
				const uint32 vscr_in = nj ? 0x00010000 : 0;
				vscr().set(vscr_in);
				execute_ppc(cvt_code + 8 * k);
				bool ok = vscr().get() == (vscr_in | cvt[k].sat);
				for (int w = 0; w < 4; w++)
					ok &= vr(5).w[w] == (w == lane ? cvt[k].d : 0u);
				if (!ok && !cvt_bad++)
					snprintf(cvt_detail, sizeof(cvt_detail), " (first: %s %d of %08x, NJ %d: %08x, vscr %08x)",
							 cvt[k].u ? "vctuxs" : "vctsxs", cvt[k].uimm, cvt[k].b, nj, vr(5).w[lane], vscr().get());
			}
		fails += cvt_bad != 0;
		checks++;
		fprintf(stderr, "PPC-ALTIVEC-SELFTEST: vct* bounds %-11s %s, %d runs%s\n",
				leg_names[leg], cvt_bad ? "FAILED" : "ok", 2 * n_cvt, cvt_detail);

		// The one-source forms' table. v0, which the vA field names, holds
		// 2.0, so that reading it in place of vB shows.
		for (int o = 0; o < n_vfp1_ops; o++) {
			int bad = 0, runs = 0;
			char vfp1_detail[160] = "";
			bool hit[sizeof(vfp1_want) / sizeof(vfp1_want[0])] = {};
			for (int m = 0; m < 4; m++) {
				fpscr() = (saved_fpscr & ~3u) | m;
				fesetround(vfp1_round[m]);
				for (int nj = 0; nj < 2; nj++)
					for (int g = 0; g < n_vfp1_groups; g++) {
						for (int w = 0; w < 4; w++) {
							vr(0).w[w] = 0x40000000;
							vr(4).w[w] = vfp1_vals[g * 4 + w];
							vr(5).w[w] = 0x5a5a5a5a;
						}
						const uint32 vscr_in = nj ? 0x00010000 : 0;
						vscr().set(vscr_in);
						execute_ppc(vfp1_code + 8 * o);
						runs++;
						uint32 *const ir = vfp1_res + (((o * 4 + m) * 2 + nj) * n_vfp1_groups + g) * 5;
						if (leg == 0) {
							for (int w = 0; w < 4; w++)
								ir[w] = vr(5).w[w];
							ir[4] = vscr().get();
						}
						for (int w = 0; w < 4; w++) {
							const uint32 b = vfp1_vals[g * 4 + w], got = vr(5).w[w];
							const uint32 nearest = vfp1_res[((o * 4 * 2 + nj) * n_vfp1_groups + g) * 5 + w];	// interpreted, RN 0
							const char *what = NULL;
							uint32 want = 0;
							if (vscr().get() != vscr_in)
								what = "VSCR changed", want = vscr_in;
							else if (got != ir[w])
								what = "interpreted", want = ir[w];
							else if (got != nearest)
								what = "round to nearest", want = nearest;
							else if ((b & 0x7fffffff) > 0x7f800000) {
								if (got != (b | 0x00400000))
									what = "the NaN made quiet", want = b | 0x00400000;
							} else
								for (int k = 0; k < n_vfp1_want; k++)
									if (vfp1_want[k].op == o && vfp1_want[k].b == b && (vfp1_want[k].nj == 2 || vfp1_want[k].nj == nj)) {
										hit[k] = true;
										if (got != vfp1_want[k].d)
											what = "the manual's figure", want = vfp1_want[k].d;
									}
							if (what && !bad++)
								snprintf(vfp1_detail, sizeof(vfp1_detail), " (first: %08x, RN %d, NJ %d: %08x, vscr %08x; %s: %08x)",
										 b, m, nj, got, vscr().get(), what, want);
						}
					}
			}
			for (int k = 0; k < n_vfp1_want; k++)
				if (vfp1_want[k].op == o && !hit[k] && !bad++)
					snprintf(vfp1_detail, sizeof(vfp1_detail), " (figure for %08x never reached)", vfp1_want[k].b);
			fails += bad != 0;
			checks++;
			fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %s table %-11s %s, %d runs%s\n",
					vfp1_ops[o].name, leg_names[leg], bad ? "FAILED" : "ok", runs, vfp1_detail);
		}

		// The operations that round, in each mode of RN, NJ off and on: vD
		// rounded to nearest, and VSCR, FPSCR and the host's mode unchanged
		for (int o = 0; o < n_rn_ops; o++) {
			int bad = 0, runs = 0;
			char rn_detail[160] = "";
			for (int m = 0; m < 4; m++)
				for (int nj = 0; nj < 2; nj++) {
					const uint32 fpscr_in = (saved_fpscr & ~3u) | m, vscr_in = nj ? 0x00010000 : 0;
					fpscr() = fpscr_in;
					fesetround(vfp1_round[m]);
					for (int w = 0; w < 4; w++) {
						vr(3).w[w] = rn_ops[o].a[w];
						vr(4).w[w] = rn_ops[o].b[w];
						vr(6).w[w] = rn_ops[o].c[w];
						vr(5).w[w] = 0x5a5a5a5a;
					}
					vscr().set(vscr_in);
					execute_ppc(rn_code + 8 * o);
					runs++;
					const char *what = NULL;
					int lane = 0;
					if (vscr().get() != vscr_in)
						what = "VSCR changed";
					else if (fpscr() != fpscr_in)
						what = "FPSCR changed";
					else if (fegetround() != vfp1_round[m])
						what = "the host's mode changed";
					else
						for (int w = 0; w < 4 && !what; w++)
							if (vr(5).w[w] != rn_ops[o].d[w])
								what = "not rounded to nearest", lane = w;
					if (what && !bad++)
						snprintf(rn_detail, sizeof(rn_detail), " (first: RN %d, NJ %d, lane %d: %08x, vscr %08x; %s, nearest %08x)",
								 m, nj, lane, vr(5).w[lane], vscr().get(), what, rn_ops[o].d[lane]);
				}
			fails += bad != 0;
			checks++;
			fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %s in each RN %-11s %s, %d runs%s\n",
					rn_ops[o].name, leg_names[leg], bad ? "FAILED" : "ok", runs, rn_detail);
		}
		{
			int bad = 0;
			char seq_detail[200] = "";
			for (int m = 0; m < 4; m++) {
				const uint32 fpscr_in = (saved_fpscr & ~3u) | m;
				fpscr() = fpscr_in;
				fesetround(vfp1_round[m]);
				for (int w = 0; w < 4; w++) {
					vr(3).w[w] = rn_seq_v3[w];
					vr(4).w[w] = rn_seq_v4[w];
					vr(6).w[w] = 0x3f800000;
					vr(8).w[w] = rn_seq_v8[w];
					vr(5).w[w] = vr(7).w[w] = vr(9).w[w] = 0x5a5a5a5a;
				}
				gpr(4) = 1;
				gpr(5) = (uint32)-2;
				gpr(6) = gpr(8) = gpr(9) = 0x5a5a5a5a;
				gpr(7) = out;
				cr().set(0x12345678);
				xer().set(0);
				vscr().set(0x00010000);		// NJ
				execute_ppc(rn_seq_code);
				const char *what = NULL;
				if (vscr().get() != 0x00010000)
					what = "VSCR changed";
				else if (fpscr() != fpscr_in)
					what = "FPSCR changed";
				else if (fegetround() != vfp1_round[m])
					what = "the host's mode changed";
				else if (gpr(6) != 0xffffffff || gpr(8) != 0xffffffff || gpr(9) != 1 || cr().get() != 0x82345678)
					what = "the integer results";
				else
					for (int k = 0; k < 3 && !what; k++)
						for (int w = 0; w < 4; w++)
							if (vr(k == 0 ? 5 : k == 1 ? 7 : 9).w[w] != rn_seq_want[k][w])
								what = "not rounded to nearest";
				if (what && !bad++)
					snprintf(seq_detail, sizeof(seq_detail), " (first: RN %d: %s; v5 %08x %08x, v7 %08x %08x, v9 %08x %08x, r6 %08x r8 %08x r9 %d cr %08x)",
							 m, what, vr(5).w[0], vr(5).w[3], vr(7).w[0], vr(7).w[1], vr(9).w[0], vr(9).w[1],
							 gpr(6), gpr(8), gpr(9), cr().get());
			}
			fails += bad != 0;
			checks++;
			fprintf(stderr, "PPC-ALTIVEC-SELFTEST: RN sequence %-11s %s, 4 runs%s\n", leg_names[leg], bad ? "FAILED" : "ok", seq_detail);
		}
		for (int t = 0; t < 2; t++) {
			int bad = 0;
			char mt_detail[200] = "";
			for (int m = 0; m < 4; m++) {
				fpscr() = m;
				fesetround(vfp1_round[m]);
				fpr_dw(1) = 1;		// FPSCR field 7: RN = 1, NI and XE clear
				for (int w = 0; w < 4; w++) {
					vr(3).w[w] = rn_mt_v3[w];
					vr(4).w[w] = rn_mt_v4[w];
					vr(5).w[w] = vr(7).w[w] = 0x5a5a5a5a;
				}
				vscr().set(0);
				execute_ppc(rn_mt_code + 0x80 * t);
				const char *what = NULL;
				if (vscr().get() != 0)
					what = "VSCR changed";
				else if (fpscr() != 1)
					what = "FPSCR not RN 1";
				else if (fegetround() != FE_TOWARDZERO)
					what = "the host's mode not toward zero";
				else
					for (int w = 0; w < 4 && !what; w++)
						if (vr(5).w[w] != rn_mt_want[w])
							what = "first not rounded to nearest";
						else if (vr(7).w[w] != rn_mt_want[w])
							what = "second not rounded to nearest";
				if (what && !bad++)
					snprintf(mt_detail, sizeof(mt_detail), " (first: RN %d: %s; v5 %08x %08x %08x %08x, v7 %08x %08x %08x %08x, fpscr %08x)",
							 m, what, vr(5).w[0], vr(5).w[1], vr(5).w[2], vr(5).w[3],
							 vr(7).w[0], vr(7).w[1], vr(7).w[2], vr(7).w[3], fpscr());
			}
			fails += bad != 0;
			checks++;
			fprintf(stderr, "PPC-ALTIVEC-SELFTEST: RN %-6s mid-block %-11s %s, 4 runs%s\n",
					rn_mt_names[t], leg_names[leg], bad ? "FAILED" : "ok", mt_detail);
		}
		fpscr() = saved_fpscr;
		fesetround(vfp1_round[saved_fpscr & 3]);
	}
#if PPC_A64_JIT
	ppc_jit_a64_enabled = jit_on;
#endif

	for (int k = 0; k < 4; k++)
		vr(3 + k) = saved_vr[k];
	vr(0) = saved_v0;
	vr(7) = saved_v7;
	vr(8) = saved_v8;
	vr(9) = saved_v9;
	vr(10) = saved_v10;
	fpr_dw(1) = saved_f1;
	vscr().set(saved_vscr);
	cr().set(saved_cr);
	xer().set(saved_xer);
	for (int k = 0; k < 6; k++)
		gpr(4 + k) = saved_gpr[k];
	free(interp_res);
	free(interp_vscr);
	free(vfp1_res);
	free(vfp1_vals);
	memcpy(Mac2HostAddr(area), save, area_size);
	free(save);
	invalidate_cache();
	fprintf(stderr, "PPC-ALTIVEC-SELFTEST: %d of %d failed\n", fails, checks);
	return fails;
}

/*
 *  SS_ISA_TEST=illegal, trap, load, store or recovered (tests/fault; no ROM
 *  is needed): runs a routine whose first instruction is an illegal one, a
 *  trap that is taken, or a load or a store where the guest has no memory,
 *  and says so if the routine went on behind it. Where the fault is not
 *  stepped over (strict mode, ignoreillegal false, ignoresegv false) the
 *  emulator stops at the instruction instead. With SS_FAULT_REPEAT=N the
 *  routine runs N times, to see that only the first fault gets a line;
 *  SS_FAULT_ADDR=HEX is another address for the load or store, and
 *  SS_FAULT_OP=NAME another instruction for it (the table below; the
 *  default is lwz or stw). With the JIT on and off, a load that is
 *  stepped over must leave 0 in what it loads into (an AltiVec element
 *  load in that element alone), an update form the address it used in
 *  its base register, and nothing else may change.
 *  "recovered" reports a fault the emulator recovers from by itself.
 */

// The address is in r4 (r6 is 8, for the indexed update forms); loads go
// to r5, r30 and r31 (lmw), f1, or v1 or one element of it. An update
// form leaves the address it used in r4 (8 on from the one given), as an
// update form whose access was done does.
enum fault_test_dest { FT_STORE, FT_GPR, FT_GPRS, FT_FPR, FT_VR, FT_VR_BYTE, FT_VR_HALF, FT_VR_WORD };
static const struct fault_test_op {
	const char *name;
	bool load;
	uint32 op;
	fault_test_dest dest;
	bool update;
} fault_test_ops[] = {
	{ "lwz",	true,	0x80a40000, FT_GPR },	// lwz r5,0(r4)
	{ "lbz",	true,	0x88a40000, FT_GPR },
	{ "lhz",	true,	0xa0a40000, FT_GPR },
	{ "lha",	true,	0xa8a40000, FT_GPR },
	{ "lwzu",	true,	0x84a40008, FT_GPR, true },	// lwzu r5,8(r4)
	{ "lbzu",	true,	0x8ca40008, FT_GPR, true },
	{ "lhzu",	true,	0xa4a40008, FT_GPR, true },
	{ "lhau",	true,	0xaca40008, FT_GPR, true },
	{ "lwzx",	true,	0x7ca0202e, FT_GPR },	// lwzx r5,0,r4
	{ "lwzux",	true,	0x7ca4306e, FT_GPR, true },	// lwzux r5,r4,r6
	{ "lmw",	true,	0xbbc40000, FT_GPRS },	// lmw r30,0(r4)
	{ "lwbrx",	true,	0x7ca0242c, FT_GPR },	// lwbrx r5,0,r4
	{ "lhbrx",	true,	0x7ca0262c, FT_GPR },
	{ "lswi",	true,	0x7ca424aa, FT_GPR },	// lswi r5,r4,4
	{ "lwarx",	true,	0x7ca02028, FT_GPR },
	{ "lfs",	true,	0xc0240000, FT_FPR },	// lfs f1,0(r4)
	{ "lfd",	true,	0xc8240000, FT_FPR },
	{ "lfsu",	true,	0xc4240008, FT_FPR, true },	// lfsu f1,8(r4)
	{ "lfdu",	true,	0xcc240008, FT_FPR, true },
	{ "lfsx",	true,	0x7c20242e, FT_FPR },	// lfsx f1,0,r4
	{ "lfdux",	true,	0x7c2434ee, FT_FPR, true },	// lfdux f1,r4,r6
	{ "lvx",	true,	0x7c2020ce, FT_VR },	// lvx v1,0,r4
	{ "lvxl",	true,	0x7c2022ce, FT_VR },
	{ "lvebx",	true,	0x7c20200e, FT_VR_BYTE },
	{ "lvehx",	true,	0x7c20204e, FT_VR_HALF },
	{ "lvewx",	true,	0x7c20208e, FT_VR_WORD },
	{ "stw",	false,	0x90a40000 },	// stw r5,0(r4)
	{ "stb",	false,	0x98a40000 },
	{ "sth",	false,	0xb0a40000 },
	{ "stwu",	false,	0x94a40008, FT_STORE, true },	// stwu r5,8(r4)
	{ "stbu",	false,	0x9ca40008, FT_STORE, true },
	{ "sthu",	false,	0xb4a40008, FT_STORE, true },
	{ "stwx",	false,	0x7ca0212e },	// stwx r5,0,r4
	{ "stwux",	false,	0x7ca4316e, FT_STORE, true },	// stwux r5,r4,r6
	{ "stmw",	false,	0xbfc40000 },	// stmw r30,0(r4)
	{ "stwbrx",	false,	0x7ca0252c },
	{ "sthbrx",	false,	0x7ca0272c },
	{ "stswi",	false,	0x7ca425aa },	// stswi r5,r4,4
	{ "stfs",	false,	0xd0240000 },	// stfs f1,0(r4)
	{ "stfd",	false,	0xd8240000 },
	{ "stfsu",	false,	0xd4240008, FT_STORE, true },	// stfsu f1,8(r4)
	{ "stfdu",	false,	0xdc240008, FT_STORE, true },
	{ "stfdx",	false,	0x7c2025ae },	// stfdx f1,0,r4
	{ "stfiwx",	false,	0x7c2027ae },
	{ "stvx",	false,	0x7c2021ce },	// stvx v1,0,r4
	{ "stvxl",	false,	0x7c2023ce },
	{ "stvebx",	false,	0x7c20210e },
	{ "stvehx",	false,	0x7c20214e },
	{ "stvewx",	false,	0x7c20218e },
	{ "dcbz",	false,	0x7c0027ec },	// dcbz 0,r4
};

/*
 *  SS_ISA_TEST=lowmem (tests/fault): the loads and stores that compiled
 *  code makes in ways of their own, at an address in the guest's low
 *  memory (0x8f0, or SS_FAULT_ADDR: a multiple of 4 from 0x20 up, below
 *  0x2fe0). On macOS on x86-64 the
 *  host cannot map its first pages, and the guest's first 12 KB are an
 *  array elsewhere (vm.hpp): an access that missed that would fault and
 *  be stepped over there, a load giving 0 and a store dropped, which is
 *  how Mac OS 9.2.2's BlockMove (lvx and stvx at 0x8f0) failed with the
 *  JIT. Each routine must load what the test wrote and store what it is
 *  given, read back by the emulator's own reads, and change nothing else
 *  in the 64 bytes from 16 below the address's 32-byte line.
 */
static const struct lowmem_test_op {
	const char *name;
	uint32 op[2];				// the routine, before li r3,0x55; blr
	enum { LMW, STMW, LWARX, STWCX, DCBZ, LVX, STVX, STFSX, STFSUX } kind;
} lowmem_test_ops[] = {
	{ "lmw",	{ 0xbbc40000 },				lowmem_test_op::LMW },		// lmw r30,0(r4)
	{ "stmw",	{ 0xbfc40000 },				lowmem_test_op::STMW },		// stmw r30,0(r4)
	{ "lwarx",	{ 0x7ca02028 },				lowmem_test_op::LWARX },	// lwarx r5,0,r4
	{ "stwcx.",	{ 0x7ce02028, 0x7ca0212d },	lowmem_test_op::STWCX },	// lwarx r7,0,r4; stwcx. r5,0,r4
	{ "dcbz",	{ 0x7c0027ec },				lowmem_test_op::DCBZ },		// dcbz 0,r4
	{ "lvx",	{ 0x7c2020ce },				lowmem_test_op::LVX },		// lvx v1,0,r4
	{ "lvxl",	{ 0x7c2022ce },				lowmem_test_op::LVX },
	{ "stvx",	{ 0x7c2021ce },				lowmem_test_op::STVX },		// stvx v1,0,r4
	{ "stvxl",	{ 0x7c2023ce },				lowmem_test_op::STVX },
	{ "stfsx",	{ 0x7c20252e },				lowmem_test_op::STFSX },	// stfsx f1,0,r4
	{ "stfsux",	{ 0x7c24356e },				lowmem_test_op::STFSUX },	// stfsux f1,r4,r6
};

int sheepshaver_cpu::lowmem_self_test(void)
{
	const char *at = getenv("SS_FAULT_ADDR");
	const uint32 ea = at ? (uint32)strtoul(at, NULL, 16) : 0x8f0;
	if (ea < 0x20 || ea >= 0x2fe0 || (ea & 3) != 0) {
		fprintf(stderr, "FAULT-TEST: lowmem: SS_FAULT_ADDR=%x is not a multiple of 4 from 0x20 up, below 0x2fe0\n", ea);
		return 2;
	}
	const uint32 first = (ea & ~31) - 16, bytes = 64, words = bytes / 4;
	uint8 save[64];
	for (uint32 k = 0; k < bytes; k++)
		save[k] = ReadMacInt8(first + k);
	const uint32 n = sizeof(lowmem_test_ops) / sizeof(lowmem_test_ops[0]);
	int fails = 0;
	for (uint32 i = 0; i < n; i++) {
		const lowmem_test_op &t = lowmem_test_ops[i];
		// A routine of its own for each, so that none runs another's
		// compiled block
		const uint32 code = RAMBase + 0x100000 + 0x40 * i;
		uint32 c = code;
		for (int k = 0; k < 2 && t.op[k] != 0; k++, c += 4)
			WriteMacInt32(c, t.op[k]);
		WriteMacInt32(c, 0x38600055);		// li r3,0x55
		WriteMacInt32(c + 4, 0x4e800020);	// blr
		// What memory holds before (each word its address's own), and
		// what it should hold after
		uint32 want[words];
		for (uint32 k = 0; k < words; k++) {
			want[k] = 0xa5000000 | (first + 4 * k);
			WriteMacInt32(first + 4 * k, want[k]);
		}
		const uint32 w = (ea - first) / 4, line16 = ((ea & ~15) - first) / 4;
		gpr(3) = 0;
		gpr(4) = t.kind == lowmem_test_op::STFSUX ? ea - 8 : ea;
		gpr(5) = 0x12345678;
		gpr(6) = 8;
		gpr(7) = 0x5a5a5a5a;
		gpr(30) = 0x13579bdf;
		gpr(31) = 0x2468ace0;
		fpr_dw(1) = UVAL64(0x3ff8000000000000);	// 1.5
		for (int j = 0; j < 4; j++)
			vr(1).w[j] = 0x0f1e2d3c + 0x01010101 * j;
		cr().set(0);
		uint32 r5 = 0x12345678, r7 = 0x5a5a5a5a, r30 = 0x13579bdf, r31 = 0x2468ace0, r4 = ea;
		uint32 v1[4];
		for (int j = 0; j < 4; j++)
			v1[j] = 0x0f1e2d3c + 0x01010101 * j;
		bool cr_eq = false;
		switch (t.kind) {
		case lowmem_test_op::LMW:   r30 = want[w]; r31 = want[w + 1]; break;
		case lowmem_test_op::STMW:  want[w] = r30; want[w + 1] = r31; break;
		case lowmem_test_op::LWARX: r5 = want[w]; break;
		case lowmem_test_op::STWCX: r7 = want[w]; want[w] = r5; cr_eq = true; break;
		case lowmem_test_op::DCBZ: {
			const uint32 line = ((ea & ~31) - first) / 4;
			for (int k = 0; k < 8; k++)
				want[line + k] = 0;
			break;
		}
		case lowmem_test_op::LVX:
			for (int j = 0; j < 4; j++)
				v1[j] = want[line16 + j];
			break;
		case lowmem_test_op::STVX:
			for (int j = 0; j < 4; j++)
				want[line16 + j] = v1[j];
			break;
		case lowmem_test_op::STFSX: want[w] = 0x3fc00000; break;
		case lowmem_test_op::STFSUX: want[w] = 0x3fc00000; r4 = ea; break;
		}
		execute_ppc(code);
		bool ok = gpr(3) == 0x55 && gpr(4) == r4 && gpr(5) == r5 && gpr(7) == r7
			&& gpr(30) == r30 && gpr(31) == r31
			&& fpr_dw(1) == UVAL64(0x3ff8000000000000);
		for (int j = 0; j < 4; j++)
			ok = ok && vr(1).w[j] == v1[j];
		if (t.kind == lowmem_test_op::STWCX)
			ok = ok && ((cr().get() >> 29) & 1) == (cr_eq ? 1u : 0u);
		int bad_word = -1;
		for (uint32 k = 0; k < words; k++)
			if (ReadMacInt32(first + 4 * k) != want[k] && bad_word < 0)
				bad_word = k;
		if (ok && bad_word < 0)
			fprintf(stderr, "FAULT-TEST: lowmem %s at %x: ok\n", t.name, ea);
		else {
			fails++;
			fprintf(stderr, "FAULT-TEST: lowmem %s at %x: FAILED: r3 = %x, r4 = %08x, r5 = %08x, r7 = %08x, r30 = %08x, r31 = %08x, v1 = %08x %08x %08x %08x, cr = %08x",
				t.name, ea, gpr(3), gpr(4), gpr(5), gpr(7), gpr(30), gpr(31),
				vr(1).w[0], vr(1).w[1], vr(1).w[2], vr(1).w[3], cr().get());
			if (bad_word >= 0)
				fprintf(stderr, ", the word at %x is %08x, not %08x", first + 4 * bad_word,
					ReadMacInt32(first + 4 * bad_word), want[bad_word]);
			fprintf(stderr, "\n");
		}
	}
	for (uint32 k = 0; k < bytes; k++)
		WriteMacInt8(first + k, save[k]);
	fprintf(stderr, "FAULT-TEST: lowmem: %d of %u failed\n", fails, n);
	FaultSummary();
	return fails ? 1 : 0;
}

int sheepshaver_cpu::fault_self_test(const char *what)
{
	if (strcmp(what, "lowmem") == 0)
		return lowmem_self_test();
	const uint32 code = RAMBase + 0x100000;
	// Where no host maps anything for the guest. Lower addresses will not
	// do everywhere: the RAM starts at 0 on some hosts, and on 64-bit
	// Windows everything from 0 to 0x60000000 can be read and written,
	// the gap between the RAM and the ROM included.
	const char *at = getenv("SS_FAULT_ADDR");
	const uint32 nowhere = at ? (uint32)strtoul(at, NULL, 16) : 0xe0000000;
	const bool load = strcmp(what, "load") == 0;
	const char *name = what;
	uint32 op;
	const fault_test_op *t = NULL;
	if (strcmp(what, "illegal") == 0)
		op = 0x00000000;
	else if (strcmp(what, "trap") == 0)
		op = 0x7fe00008;					// trap (tw 31,r0,r0)
	else if (load || strcmp(what, "store") == 0) {
		const char *wanted = getenv("SS_FAULT_OP");
		name = wanted ? wanted : (load ? "lwz" : "stw");
		for (size_t i = 0; i < sizeof(fault_test_ops) / sizeof(fault_test_ops[0]); i++)
			if (strcmp(fault_test_ops[i].name, name) == 0 && fault_test_ops[i].load == load)
				t = &fault_test_ops[i];
		if (t == NULL) {
			fprintf(stderr, "FAULT-TEST: SS_FAULT_OP=%s is no %s this test knows\n", name, what);
			return 2;
		}
		op = t->op;
#if (defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)) && !(defined(__linux__) && defined(__x86_64__))
		// Compiled code makes lvx with an SSE load, which the handler
		// steps over on Linux x86-64 only (AGENTS.md, guest faults):
		// elsewhere the emulator ends at it
		if (t->dest == FT_VR && PrefsFindBool("jit")) {
			fprintf(stderr, "FAULT-TEST: not run: on this host the fault handler cannot step over the vector load that compiled code makes for %s\n", name);
			return 0;
		}
#endif
	} else if (strcmp(what, "recovered") == 0) {
		FaultRecovered("the test's fault");
		fprintf(stderr, "FAULT-TEST: recovered, and on\n");
		return 0;
	} else {
		return 2;
	}
	const char *repeat = getenv("SS_FAULT_REPEAT");
	const int runs = repeat ? atoi(repeat) : 1;
	WriteMacInt32(code, op);
	WriteMacInt32(code + 4, 0x38600055);	// li r3,0x55
	WriteMacInt32(code + 8, 0x4e800020);	// blr
	const uint32 r6 = gpr(6), r30 = gpr(30), r31 = gpr(31);
	bool results_right = true;
	for (int i = 0; i < runs; i++) {
		gpr(3) = 0;
		gpr(4) = nowhere;
		gpr(6) = 8;
		gpr(5) = gpr(30) = gpr(31) = 0x5a5a5a5a;
		fpr_dw(1) = UVAL64(0x5a5a5a5a5a5a5a5a);
		for (int j = 0; j < 4; j++)
			vr(1).w[j] = 0x5a5a5a5a;
		execute_ppc(code);
		if (gpr(3) != 0x55)
			break;
		// What the load would have written, and nothing else, is 0; an
		// update form leaves the address it used in r4
		if (t != NULL) {
			const uint32 ea = nowhere + (t->update ? 8 : 0);
			uint32 v1[4];
			for (int j = 0; j < 4; j++)
				v1[j] = t->dest == FT_VR ? 0 : 0x5a5a5a5a;
			// An element load: the element at the address's place in its
			// 16 bytes (w[0] holds the bytes at 0 to 3, the one at 0 its
			// most significant)
			const int w = (ea >> 2) & 3;
			if (t->dest == FT_VR_WORD)
				v1[w] = 0;
			else if (t->dest == FT_VR_HALF)
				v1[w] &= ~(0xffff0000u >> (8 * (ea & 2)));
			else if (t->dest == FT_VR_BYTE)
				v1[w] &= ~(0xff000000u >> (8 * (ea & 3)));
			bool ok = gpr(5) == (t->dest == FT_GPR ? 0 : 0x5a5a5a5a)
				&& gpr(30) == (t->dest == FT_GPRS ? 0 : 0x5a5a5a5a) && gpr(31) == (t->dest == FT_GPRS ? 0 : 0x5a5a5a5a)
				&& fpr_dw(1) == (t->dest == FT_FPR ? 0 : UVAL64(0x5a5a5a5a5a5a5a5a))
				&& gpr(4) == (t->update ? ea : nowhere);
			for (int j = 0; j < 4; j++)
				ok = ok && vr(1).w[j] == v1[j];
			if (!ok && results_right) {
				results_right = false;
				fprintf(stderr, "FAULT-TEST: FAILED: the skipped %s left r4 = %08x, r5 = %08x, r30 = %08x, r31 = %08x, f1 = %016llx, v1 = %08x %08x %08x %08x\n",
					name, gpr(4), gpr(5), gpr(30), gpr(31), (unsigned long long)fpr_dw(1), vr(1).w[0], vr(1).w[1], vr(1).w[2], vr(1).w[3]);
			}
		}
	}
	const bool went_on = gpr(3) == 0x55;
	gpr(6) = r6;
	gpr(30) = r30;
	gpr(31) = r31;
	fprintf(stderr, "FAULT-TEST: %s at %08x stepped over, r3 = %x\n", what, code, went_on ? 0x55 : gpr(3));
	if (t != NULL && went_on && results_right)
		fprintf(stderr, "FAULT-TEST: the skipped %s %s%s\n", name, load ? "loaded 0" : "changed no register",
			t->update ? ", and left the address in r4" : "");
	FaultSummary();
	return went_on && results_right ? 0 : 1;
}

/*
 *  SS_ISA_TEST: recorded results for every instruction (tests/isa), and
 *  with SS_ISA_TEST=bench the floating-point and AltiVec speed test
 */

#include "isa_bench.inc"
#include "isa_test.inc"

void init_emul_ppc(void)
{
	// Get pointer to KernelData in host address space
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);

	// What a guest fault does (strict_mode.h): the prefs are read by now
	StrictModeInit();

	// The guest's time base starts at zero now
	timebase_start_usec = GetTicks_usec();

	// Initialize main CPU emulator
	ppc_cpu = new sheepshaver_cpu();
	sheepshaver_cpu::watch_illegal();
	sigsegv_set_dump_state(sigsegv_dump_guest_state);
	ppc_cpu->set_register(powerpc_registers::GPR(3), any_register((uint32)ROMBase + 0x30d000));
	ppc_cpu->set_register(powerpc_registers::GPR(4), any_register(KernelDataAddr + 0x1000));
	WriteMacInt32(XLM_RUN_MODE, MODE_68K);

	// NewWorld ROMs run by the host pseudo-kernel start at the 68k
	// emulator's own entry
	if (NewWorldActive()) {
		pk_entry = core_hooks::newworld->start(ppc_cpu->registers());
		if (pk_entry == 0) {
			fprintf(stderr, "NewWorld: the pseudo-kernel could not start\n");
			QuitEmulator();
		}
		ppc_cpu->set_syscall_callback(pk_syscall);
	}
	if (getenv("SS_ALTIVEC_SELFTEST") && getenv("SS_ALTIVEC_SELFTEST")[0] == '1') {
		const int fails = ppc_cpu->altivec_self_test();
		fflush(stderr);
		_exit(fails ? 1 : 0);
	}

#if PPC_A64_JIT
	if (getenv("SS_JIT_SELFTEST") && getenv("SS_JIT_SELFTEST")[0] == '1') {
		if (!ppc_jit_a64_enabled)
			fprintf(stderr, "PPC-JIT-A64-SELFTEST: the JIT is off (prefs: jit)\n");
		const int fails = ppc_jit_a64_enabled ? ppc_cpu->jit_self_test() : 1;
		fflush(stderr);
		_exit(fails ? 1 : 0);
	}
#endif

#if ENABLE_MON
	// Install "regs" command in cxmon
	mon_add_command("regs", dump_registers, "regs                     Dump PowerPC registers\n");
	mon_add_command("log", dump_log, "log                      Dump PowerPC emulation log\n");
#endif

#if EMUL_TIME_STATS
	emul_start_time = clock();
#endif
}

/*
 *  Deinitialize emulation
 */

void exit_emul_ppc(void)
{
#if EMUL_TIME_STATS
	clock_t emul_end_time = clock();

	printf("### Statistics for SheepShaver emulation parts\n");
	const clock_t emul_time = emul_end_time - emul_start_time;
	printf("Total emulation time : %.1f sec\n", double(emul_time) / double(CLOCKS_PER_SEC));
	printf("Total interrupt count: %d (%2.1f Hz)\n", interrupt_count,
		   (double(interrupt_count) * CLOCKS_PER_SEC) / double(emul_time));
	printf("Total ppc interrupt count: %d (%2.1f %%)\n", ppc_interrupt_count,
		   (double(ppc_interrupt_count) * 100.0) / double(interrupt_count));

#define PRINT_STATS(LABEL, VAR_PREFIX) do {								\
		printf("Total " LABEL " count : %d\n", VAR_PREFIX##_count);		\
		printf("Total " LABEL " time  : %.1f sec (%.1f%%)\n",			\
			   double(VAR_PREFIX##_time) / double(CLOCKS_PER_SEC),		\
			   100.0 * double(VAR_PREFIX##_time) / double(emul_time));	\
	} while (0)

	PRINT_STATS("Execute68k[Trap] execution", exec68k);
	PRINT_STATS("NativeOp execution", native_exec);
	PRINT_STATS("MacOS routine execution", macos_exec);

#undef PRINT_STATS
	printf("\n");
#endif

	// What was stepped over in this run
	FaultSummary();

	// Cleared first: a fault in another thread meanwhile must not find a
	// CPU half deleted
	sheepshaver_cpu *cpu = ppc_cpu;
	ppc_cpu = NULL;
	delete cpu;
}

#if PPC_ENABLE_JIT && PPC_REENTRANT_JIT
// Initialize EmulOp trampolines
void init_emul_op_trampolines(basic_dyngen & dg)
{
	typedef void (*func_t)(dyngen_cpu_base, uint32);
	func_t func;

	// EmulOp
	emul_op_trampoline = dg.gen_start();
	func = &sheepshaver_cpu::call_execute_emul_op;
	dg.gen_invoke_CPU_T0(func);
	dg.gen_exec_return();
	dg.gen_end();

	// NativeOp
	native_op_trampoline = dg.gen_start();
	func = &sheepshaver_cpu::call_execute_native_op;
	dg.gen_invoke_CPU_T0(func);	
	dg.gen_exec_return();
	dg.gen_end();

	D(bug("EmulOp trampoline:   %p\n", emul_op_trampoline));
	D(bug("NativeOp trampoline: %p\n", native_op_trampoline));
}
#endif

/*
 *  Emulation loop
 */

void emul_ppc(uint32 entry)
{
	if (NewWorldActive())
		entry = pk_entry;
#if 0
	ppc_cpu->start_log();
#endif
	// start emulation loop and enable code translation or caching
	ppc_cpu->execute(entry);
}

/*
 *  Handle PowerPC interrupt
 */

void TriggerInterrupt(void)
{
	idle_resume();
#if 0
  WriteMacInt32(0x16a, ReadMacInt32(0x16a) + 1);
#else
  // Trigger interrupt to main cpu only
  if (ppc_cpu)
	  ppc_cpu->trigger_interrupt();
#endif
  // After the CPU's flag is set, so that the pseudo-kernel's sleep ends
  // with the interrupt ready to be taken
  if (NewWorldActive())
	  core_hooks::newworld->kick();
}

/*
 *  An interrupt that the guest cannot take now, because it has interrupts
 *  disabled (XLM_IRQ_NEST) or is in the nanokernel, is kept, as the
 *  hardware keeps it: the request is raised again, and the interrupt is
 *  taken at the first check after the guest can take it. It used to be
 *  dropped, its flags left for the next 60 Hz tick, which only sets them
 *  again; a guest that goes in and out of the 68k emulator all the time
 *  (Nanosaur 1.1.6 on Mac OS 8.6) lost half to five sixths of its ticks,
 *  and key presses shorter than the gaps between them. Every check
 *  while one is kept costs a return to the dispatcher, so a request is kept
 *  for 4 ms, as long as the 60 Hz thread waits for the level to come down,
 *  and then left to the next tick.
 */

static uint64 interrupt_kept_since = 0;

static void keep_interrupt(void)
{
	if (InterruptFlags == 0) {
		interrupt_kept_since = 0;
		return;
	}
	const uint64 now = GetTicks_usec();
	if (interrupt_kept_since == 0)
		interrupt_kept_since = now;
	if (now - interrupt_kept_since < 4000)
		ppc_cpu->trigger_interrupt();
	else
		interrupt_kept_since = 0;
}

// Interrupts taken from native code or an EmulOp below, being handled:
// their handlers, and the VBL and deferred tasks run as they end, run
// inside (GuestHeapCall). One taken in the 68k emulator is only posted
// to it here, and is not counted.
static int guest_interrupt_depth = 0;

int GuestInterruptDepth(void)
{
	return guest_interrupt_depth;
}

void HandleInterrupt(powerpc_registers *r)
{
#ifdef USE_SDL_VIDEO
	// We must fill in the events queue in the same thread that did call SDL_SetVideoMode()
	// Not on every interrupt, though: they come from several sources, a
	// pump costs tens of microseconds on macOS, and it was 4.5% of this
	// thread's time in a profile. Every 4 ms is ample for input.
	{
		static uint64 last_pump = 0;
#if SDL_VERSION_ATLEAST(3, 0, 0)
		const uint64 now = SDL_GetTicksNS();
#else
		// SDL2 and 1.2 count whole milliseconds; a wrap after 49 days
		// only brings one pump early
		const uint64 now = (uint64)SDL_GetTicks() * 1000000;
#endif
		if (now - last_pump >= 4000000) {
			last_pump = now;
			const uint64 stats_pump = VideoStatsNow();
			SDL_PumpEvents();
			VideoStatsPump(stats_pump);
		}
	}
#endif

#ifdef ENABLE_SEAMLESS
	// A request from the redraw thread to present, between two guest
	// ticks. Nothing for the guest in that.
	// (The pseudo-kernel's interrupt at the end of an MP task's slice
	// carries no flag either: it goes on.)
	if (VideoHostPresentPending() && InterruptFlags == 0 && !(NewWorldActive() && core_hooks::newworld->slice_due()))
		return;
#endif

	// The NewWorld pseudo-kernel delivers its own interrupts
	if (NewWorldActive()) {
		core_hooks::newworld->interrupt(r, ppc_cpu->execute_nesting() > 1);
		return;
	}

	// Interrupts disabled: keep the request until they are enabled
	if (int32(ReadMacInt32(XLM_IRQ_NEST)) > 0) {
		keep_interrupt();
		return;
	}

	// Update interrupt count
#if EMUL_TIME_STATS
	interrupt_count++;
#endif

	// Interrupt action depends on current run mode
	switch (ReadMacInt32(XLM_RUN_MODE)) {
	case MODE_68K:
		// 68k emulator active, trigger 68k interrupt level 1
		WriteMacInt16(ReadMacInt32(KERNEL_DATA_BASE + 0x67c), 1);
		r->cr.set(r->cr.get() | ReadMacInt32(KERNEL_DATA_BASE + 0x674));
		break;
    
#if INTERRUPTS_IN_NATIVE_MODE
	case MODE_NATIVE:
		// 68k emulator inactive, in nanokernel?
		if (r->gpr[1] != KernelDataAddr) {

			// Prepare for 68k interrupt level 1
			WriteMacInt16(ReadMacInt32(KERNEL_DATA_BASE + 0x67c), 1);
			WriteMacInt32(ReadMacInt32(KERNEL_DATA_BASE + 0x658) + 0xdc,
						  ReadMacInt32(ReadMacInt32(KERNEL_DATA_BASE + 0x658) + 0xdc)
						  | ReadMacInt32(KERNEL_DATA_BASE + 0x674));
      
			// Execute nanokernel interrupt routine (this will activate the 68k emulator)
			DisableInterrupt();
			guest_interrupt_depth++;
			if (ROMType == ROMTYPE_NEWWORLD)
				ppc_cpu->interrupt(ROMBase + 0x312b1c);
			else
				ppc_cpu->interrupt(ROMBase + 0x312a3c);
			guest_interrupt_depth--;
		} else {
			// In the nanokernel: keep the request until it has left
			keep_interrupt();
			return;
		}
		break;
#endif
    
#if INTERRUPTS_IN_EMUL_OP_MODE
	case MODE_EMUL_OP:
		// 68k emulator active, within EMUL_OP routine, execute 68k interrupt routine directly when interrupt level is 0
		if ((ReadMacInt32(XLM_68K_R25) & 7) == 0) {
#if EMUL_TIME_STATS
			const clock_t interrupt_start = clock();
#endif
#if 1
			// Execute full 68k interrupt routine
			M68kRegisters r;
			uint32 old_r25 = ReadMacInt32(XLM_68K_R25);	// Save interrupt level
			WriteMacInt32(XLM_68K_R25, 0x21);			// Execute with interrupt level 1
			static const uint8 proc_template[] = {
				0x3f, 0x3c, 0x00, 0x00,			// move.w	#$0000,-(sp)	(fake format word)
				0x48, 0x7a, 0x00, 0x0a,			// pea		@1(pc)			(return address)
				0x40, 0xe7,						// move		sr,-(sp)		(saved SR)
				0x20, 0x78, 0x00, 0x064,		// move.l	$64,a0
				0x4e, 0xd0,						// jmp		(a0)
				M68K_RTS >> 8, M68K_RTS & 0xff	// @1
			};
			BUILD_SHEEPSHAVER_PROCEDURE(proc);
			guest_interrupt_depth++;
			Execute68k(proc, &r);
			guest_interrupt_depth--;
			WriteMacInt32(XLM_68K_R25, old_r25);		// Restore interrupt level
#else
			// Only update cursor
			if (HasMacStarted()) {
				if (InterruptFlags & INTFLAG_VIA) {
					ClearInterruptFlag(INTFLAG_VIA);
					ADBInterrupt();
					ExecuteNative(NATIVE_VIDEO_VBL);
				}
			}
#endif
#if EMUL_TIME_STATS
			interrupt_time += (clock() - interrupt_start);
#endif
		}
		break;
#endif
	}
	interrupt_kept_since = 0;
}

void sheepshaver_cpu::call_execute_native_op(powerpc_cpu * cpu, uint32 selector) {
	static_cast<sheepshaver_cpu *>(cpu)->execute_native_op(selector);
}

// Execute NATIVE_OP routine
void sheepshaver_cpu::execute_native_op(uint32 selector)
{
#if EMUL_TIME_STATS
	native_exec_count++;
	const clock_t native_exec_start = clock();
#endif
	fpscr_sync();

	switch (selector) {
	case NATIVE_PATCH_NAME_REGISTRY:
		DoPatchNameRegistry();
		break;
	case NATIVE_VIDEO_INSTALL_ACCEL:
		VideoInstallAccel();
		break;
	case NATIVE_VIDEO_VBL:
		VideoVBL();
		break;
	case NATIVE_VIDEO_DO_DRIVER_IO:
		gpr(3) = (int32)(int16)VideoDoDriverIO(gpr(3), gpr(4), gpr(5), gpr(6), gpr(7));
		break;
	case NATIVE_ETHER_AO_GET_HWADDR:
		AO_get_ethernet_address(gpr(3));
		break;
	case NATIVE_ETHER_AO_ADD_MULTI:
		AO_enable_multicast(gpr(3));
		break;
	case NATIVE_ETHER_AO_DEL_MULTI:
		AO_disable_multicast(gpr(3));
		break;
	case NATIVE_ETHER_AO_SEND_PACKET:
		AO_transmit_packet(gpr(3));
		break;
	case NATIVE_ETHER_IRQ:
		EtherIRQ();
		break;
	case NATIVE_AWACS_IRQ:
		core_hooks::newworld->sound_interrupt();
		break;
	case NATIVE_ETHER_INIT:
		gpr(3) = InitStreamModule((void *)gpr(3));
		break;
	case NATIVE_ETHER_TERM:
		TerminateStreamModule();
		break;
	case NATIVE_ETHER_OPEN:
		gpr(3) = ether_open((queue_t *)gpr(3), (void *)gpr(4), gpr(5), gpr(6), (void*)gpr(7));
		break;
	case NATIVE_ETHER_CLOSE:
		gpr(3) = ether_close((queue_t *)gpr(3), gpr(4), (void *)gpr(5));
		break;
	case NATIVE_ETHER_WPUT:
		gpr(3) = ether_wput((queue_t *)gpr(3), (mblk_t *)gpr(4));
		break;
	case NATIVE_ETHER_RSRV:
		gpr(3) = ether_rsrv((queue_t *)gpr(3));
		break;
	case NATIVE_ETHER_NEW_PTR_SYS:
		gpr(3) = EtherDriverNewPtrSys(gpr(3));
		break;
	case NATIVE_ETHER_DISPOSE_PTR:
		EtherDriverDisposePtr(gpr(3));
		break;
	case NATIVE_ETHER_ALLOCB:
		gpr(3) = EtherDriverAllocb(gpr(3), gpr(4));
		break;
	case NATIVE_RAVE:
	case NATIVE_OPENGL:
	case NATIVE_GAMEPAD: {
		// A guest-facing service: its registered routine takes the registers (thunks.h)
		const NativeServiceProc service = NativeServiceEntry(selector);
		if (service == NULL) {
			printf("FATAL: NATIVE_OP %d called with no service registered\n", selector);
			FaultStop("a NATIVE_OP with no service registered");
			break;
		}
		// The routine indexes the registers as arrays
		static_assert(sizeof(powerpc_fpr) == sizeof(double), "a register per double");
		service(&gpr(0), &fpr(0));
		break;
	}
	case NATIVE_NQD_SYNC_HOOK:
		gpr(3) = NQD_sync_hook(gpr(3));
		break;
	case NATIVE_NQD_UNKNOWN_HOOK:
		gpr(3) = NQD_unknown_hook(gpr(3));
		break;
	case NATIVE_NQD_OP_HOOK_1: gpr(3) = NQD_op_hook(gpr(3), 1); break;
	case NATIVE_NQD_OP_HOOK_3: gpr(3) = NQD_op_hook(gpr(3), 3); break;
	case NATIVE_NQD_OP_HOOK_4: gpr(3) = NQD_op_hook(gpr(3), 4); break;
	case NATIVE_NQD_OP_HOOK_5: gpr(3) = NQD_op_hook(gpr(3), 5); break;
	case NATIVE_NQD_OP_HOOK_6: gpr(3) = NQD_op_hook(gpr(3), 6); break;
	case NATIVE_NQD_OP_HOOK_7: gpr(3) = NQD_op_hook(gpr(3), 7); break;
	case NATIVE_NQD_BITBLT_HOOK:
		gpr(3) = NQD_bitblt_hook(gpr(3));
		break;
	case NATIVE_NQD_BITBLT:
		NQD_bitblt(gpr(3));
		break;
	case NATIVE_NQD_FILLRECT_HOOK:
		gpr(3) = NQD_fillrect_hook(gpr(3));
		break;
	case NATIVE_NQD_INVRECT:
		NQD_invrect(gpr(3));
		break;
	case NATIVE_NQD_FILLRECT:
		NQD_fillrect(gpr(3));
		break;
	case NATIVE_ICON_DEPTH:
		// In place of Icon Services' read of the current device's pixel size: the
		// depth to draw an icon at. The routine keeps the icon's rectangle in r23,
		// and the device and port from GetGWorld at 312 and 316 on its stack (video.cpp)
		gpr(22) = (int32)IconDrawDepth((int16)ReadMacInt16(gpr(3) + 32), ReadMacInt32(gpr(1) + 312), ReadMacInt32(gpr(1) + 316), gpr(23));
		break;
	case NATIVE_SERIAL_NOTHING:
	case NATIVE_SERIAL_OPEN:
	case NATIVE_SERIAL_PRIME_IN:
	case NATIVE_SERIAL_PRIME_OUT:
	case NATIVE_SERIAL_CONTROL:
	case NATIVE_SERIAL_STATUS:
	case NATIVE_SERIAL_CLOSE: {
		typedef int16 (*SerialCallback)(uint32, uint32);
		static const SerialCallback serial_callbacks[] = {
			SerialNothing,
			SerialOpen,
			SerialPrimeIn,
			SerialPrimeOut,
			SerialControl,
			SerialStatus,
			SerialClose
		};
		gpr(3) = serial_callbacks[selector - NATIVE_SERIAL_NOTHING](gpr(3), gpr(4));
		break;
	}
	case NATIVE_GET_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_RESOURCE));
		break;
	case NATIVE_GET_1_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_1_RESOURCE));
		break;
	case NATIVE_GET_IND_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_IND_RESOURCE));
		break;
	case NATIVE_GET_1_IND_RESOURCE:
		get_resource(ReadMacInt32(XLM_GET_1_IND_RESOURCE));
		break;
	case NATIVE_R_GET_RESOURCE:
		get_resource(ReadMacInt32(XLM_R_GET_RESOURCE));
		break;
	case NATIVE_MAKE_EXECUTABLE:
		MakeExecutable(0, gpr(4), gpr(5));
		break;
	case NATIVE_CHECK_LOAD_INVOC:
		check_load_invoc(gpr(3), gpr(4), gpr(5));
		break;
	case NATIVE_NAMED_CHECK_LOAD_INVOC:
		named_check_load_invoc(gpr(3), gpr(4), gpr(5));
		break;
	default:
		printf("FATAL: NATIVE_OP called with bogus selector %d\n", selector);
		FaultStop("a NATIVE_OP with a bogus selector");
		break;
	}
	fpscr_discard();

#if EMUL_TIME_STATS
	native_exec_time += (clock() - native_exec_start);
#endif
}

/*
 *  Execute 68k subroutine (must be ended with EXEC_RETURN)
 *  This must only be called by the emul_thread when in EMUL_OP mode
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68k(uint32 pc, M68kRegisters *r)
{
	ppc_cpu->execute_68k(pc, r);
}

/*
 *  Execute 68k A-Trap from EMUL_OP routine
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68kTrap(uint16 trap, M68kRegisters *r)
{
	if (GuestTrapUsesHeap(trap))
		GuestHeapCall("Execute68kTrap()", trap);
	SheepVar proc_var(4);
	uint32 proc = proc_var.addr();
	WriteMacInt16(proc, trap);
	WriteMacInt16(proc + 2, M68K_RTS);
	Execute68k(proc, r);
}

/*
 *  Call MacOS PPC code
 */

uint32 call_macos(uint32 tvect)
{
	return ppc_cpu->execute_macos_code(tvect, 0, NULL);
}

uint32 call_macos1(uint32 tvect, uint32 arg1)
{
	const uint32 args[] = { arg1 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2)
{
	const uint32 args[] = { arg1, arg2 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3)
{
	const uint32 args[] = { arg1, arg2, arg3 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos4(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4)
{
	const uint32 args[] = { arg1, arg2, arg3, arg4 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos5(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5)
{
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos6(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6)
{
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5, arg6 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos7(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6, uint32 arg7)
{
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5, arg6, arg7 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}

uint32 call_macos8(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6, uint32 arg7, uint32 arg8)
{
	const uint32 args[] = { arg1, arg2, arg3, arg4, arg5, arg6, arg7, arg8 };
	return ppc_cpu->execute_macos_code(tvect, sizeof(args)/sizeof(args[0]), args);
}
