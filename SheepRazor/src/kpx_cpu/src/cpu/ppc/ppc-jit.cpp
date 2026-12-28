/*
 *  ppc-jit.cpp - PowerPC dynamic translation (mid-level)
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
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
#include <stdlib.h>
#include <stddef.h>

#if ENABLE_DYNGEN

#include "cpu/jit/dyngen-exec.h"
#include "cpu/ppc/ppc-jit.hpp"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-fpscr.hpp"
#include "cpu/ppc/ppc-instructions.hpp"
#include "cpu/ppc/ppc-operands.hpp"
#include "utils/utils-cpuinfo.hpp"
#include "mathlib/mathlib.hpp"
#include "utils/utils-sentinel.hpp"

// reg_T3 is a member of powerpc_dyngen exactly where there is no REG_T3
#if defined(REG_T3) == defined(POWERPC_DYNGEN_T3_IN_MEMORY)
#error "powerpc_dyngen::reg_T3 and REG_T3 disagree (ppc-dyngen.hpp)"
#endif

// Mid-level code generator info
const powerpc_jit::jit_info_t *powerpc_jit::jit_info[PPC_I(MAX)];

// PowerPC JIT initializer
powerpc_jit::powerpc_jit(dyngen_cpu_base cpu)
	: powerpc_dyngen(cpu)
{
}

// An operand that refers to an address relative to the emulated machine
static x86_memory_operand vm_memory_operand(int32 d, int b, int i = X86_NOREG, int s = 1) {
	return x86_memory_operand(d + VMBaseDiff, b, i, s);
}

#if PPC_JIT_X86_VM_CHECK
// The test's jump (gen_x86_jump_if_vm_moved) in the vector access just
// compiled, which its emitter, called through jit_info, cannot return:
// ppc-translate.cpp takes it after each one. One code generator compiles
// at a time.
static uint8 *x86_vm_jump = NULL;

uint8 *powerpc_jit::take_x86_vm_jump(void)
{
	uint8 *jump = x86_vm_jump;
	x86_vm_jump = NULL;
	return jump;
}
#define X86_VM_CHECK_T0(BYTES) (x86_vm_jump = gen_x86_jump_if_vm_moved(false, BYTES))
#else
#define X86_VM_CHECK_T0(BYTES) ((void)0)
#endif

bool powerpc_jit::initialize(void)
{
	if (!powerpc_dyngen::initialize())
		return false;

	static bool once = true;

	if (once) {
		once = false;

		// default to no handler
		static const jit_info_t jit_not_available = {
			-1,
			(gen_handler_t)&powerpc_jit::gen_not_available,
		};
		for (int i = 0; i < PPC_I(MAX); i++)
			jit_info[i] = &jit_not_available;

		// generic altivec handlers
		static const jit_info_t gen_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_vector_generic_##GEN_OP, &powerpc_dyngen::gen_op_##DYNGEN_OP }
			DEFINE_OP(VADDFP,	2, vaddfp_VD_V0_V1),
			DEFINE_OP(VSUBFP,	2, vsubfp_VD_V0_V1),
			DEFINE_OP(VMADDFP,	3, vmaddfp_VD_V0_V1_V2),
			DEFINE_OP(VNMSUBFP,	3, vnmsubfp_VD_V0_V1_V2),
			DEFINE_OP(VAND,		2, vand_VD_V0_V1),
			DEFINE_OP(VANDC,	2, vandc_VD_V0_V1),
			DEFINE_OP(VNOR,		2, vnor_VD_V0_V1),
			DEFINE_OP(VOR,		2, vor_VD_V0_V1),
			DEFINE_OP(VXOR,		2, vxor_VD_V0_V1),
			DEFINE_OP(MFVSCR,	1, mfvscr_VD),
			DEFINE_OP(MTVSCR,	1, mtvscr_V0),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_vector_generic_##GEN_OP, }
			DEFINE_OP(LVX,		load),
			DEFINE_OP(LVXL,		load),
			DEFINE_OP(LVEWX,	load_word),
			DEFINE_OP(STVX,		store),
			DEFINE_OP(STVXL,	store),
			DEFINE_OP(STVEWX,	store_word),
#undef DEFINE_OP
		};
		for (int i = 0; i < sizeof(gen_vector) / sizeof(gen_vector[0]); i++)
			jit_info[gen_vector[i].mnemo] = &gen_vector[i];

#if defined(__i386__) || defined(__x86_64__)
		// x86 optimized handlers
		static const jit_info_t x86_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_x86_##GEN_OP, }
			DEFINE_OP(MTVSCR,	mtvscr),
			DEFINE_OP(MFVSCR,	mfvscr),
			DEFINE_OP(LVX,		lvx),
			DEFINE_OP(LVXL,		lvx),
			DEFINE_OP(STVX,		stvx),
			DEFINE_OP(STVXL,	stvx)
#undef DEFINE_OP
		};
		for (int i = 0; i < sizeof(x86_vector) / sizeof(x86_vector[0]); i++)
			jit_info[x86_vector[i].mnemo] = &x86_vector[i];

		// MMX optimized handlers
		static const jit_info_t mmx_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_mmx_arith_##GEN_OP, &powerpc_dyngen::gen_op_mmx_##DYNGEN_OP }
			DEFINE_OP(VADDUBM,	2, vaddubm),
			DEFINE_OP(VADDUHM,	2, vadduhm),
			DEFINE_OP(VADDUWM,	2, vadduwm),
			DEFINE_OP(VAND,		2, vand),
			DEFINE_OP(VANDC,	2, vandc),
			DEFINE_OP(VCMPEQUB,	c, vcmpequb),
			DEFINE_OP(VCMPEQUH,	c, vcmpequh),
			DEFINE_OP(VCMPEQUW,	c, vcmpequw),
			DEFINE_OP(VCMPGTSB,	c, vcmpgtsb),
			DEFINE_OP(VCMPGTSH,	c, vcmpgtsh),
			DEFINE_OP(VCMPGTSW,	c, vcmpgtsw),
			DEFINE_OP(VOR,		2, vor),
			DEFINE_OP(VSUBUBM,	2, vsububm),
			DEFINE_OP(VSUBUHM,	2, vsubuhm),
			DEFINE_OP(VSUBUWM,	2, vsubuwm),
			DEFINE_OP(VXOR,		2, vxor)
#undef DEFINE_OP
		};
		if (cpuinfo_check_mmx()) {
			for (int i = 0; i < sizeof(mmx_vector) / sizeof(mmx_vector[0]); i++)
				jit_info[mmx_vector[i].mnemo] = &mmx_vector[i];
		}

		// SSE optimized handlers
		static const jit_info_t sse_vector[] = {
			// new MMX instructions brought into SSE capable CPUs
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_mmx_arith_##GEN_OP, &powerpc_dyngen::gen_op_mmx_##DYNGEN_OP }
			DEFINE_OP(VMAXSH,	2, vmaxsh),
			DEFINE_OP(VMAXUB,	2, vmaxub),
			DEFINE_OP(VMINSH,	2, vminsh),
			DEFINE_OP(VMINUB,	2, vminub),
#undef DEFINE_OP
			// full SSE instructions
#define DEFINE_OP(MNEMO, GEN_OP, TYPE_OP, SSE_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_arith_##GEN_OP, (X86_INSN_SSE_##TYPE_OP << 8) | X86_SSE_##SSE_OP }
			DEFINE_OP(VADDFP,	2, PS,ADD),
			DEFINE_OP(VAND,		2, PS,AND),
			DEFINE_OP(VANDC,	s, PS,ANDN),
			DEFINE_OP(VMAXFP,	2, PS,MAX),
			DEFINE_OP(VMINFP,	2, PS,MIN),
			DEFINE_OP(VOR,		2, PS,OR),
			DEFINE_OP(VSUBFP,	2, PS,SUB),
			DEFINE_OP(VXOR,		2, PS,XOR),
			DEFINE_OP(VMINUB,	2, PI,PMINUB),
			DEFINE_OP(VMAXUB,	2, PI,PMAXUB),
			DEFINE_OP(VMINSH,	2, PI,PMINSW),
			DEFINE_OP(VMAXSH,	2, PI,PMAXSW),
			DEFINE_OP(VAVGUB,	2, PI,PAVGB),
			DEFINE_OP(VAVGUH,	2, PI,PAVGW),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, COND) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_arith_c, X86_SSE_CC_##COND }
			DEFINE_OP(VCMPEQFP,	EQ),
			DEFINE_OP(VCMPGEFP,	GE),
			DEFINE_OP(VCMPGTFP,	GT),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_##GEN_OP }
			DEFINE_OP(VSEL,		vsel),
			DEFINE_OP(VMADDFP,	vmaddfp),
			DEFINE_OP(VNMSUBFP,	vnmsubfp)
#undef DEFINE_OP
		};

		if (cpuinfo_check_sse()) {
			for (int i = 0; i < sizeof(sse_vector) / sizeof(sse_vector[0]); i++)
				jit_info[sse_vector[i].mnemo] = &sse_vector[i];
		}

		// SSE2 optimized handlers
		static const jit_info_t sse2_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, TYPE_OP, SSE_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse2_arith_##GEN_OP, (X86_INSN_SSE_##TYPE_OP << 8) | X86_SSE_##SSE_OP }
			DEFINE_OP(VADDUBM,	2, PI,PADDB),
			DEFINE_OP(VADDUHM,	2, PI,PADDW),
			DEFINE_OP(VADDUWM,	2, PI,PADDD),
			DEFINE_OP(VSUBUBM,	2, PI,PSUBB),
			DEFINE_OP(VSUBUHM,	2, PI,PSUBW),
			DEFINE_OP(VSUBUWM,	2, PI,PSUBD),
			DEFINE_OP(VAND,		2, PI,PAND),
			DEFINE_OP(VANDC,	s, PI,PANDN),
			DEFINE_OP(VOR,		2, PI,POR),
			DEFINE_OP(VXOR,		2, PI,PXOR),
			DEFINE_OP(VCMPEQUB,	c, PI,PCMPEQB),
			DEFINE_OP(VCMPEQUH,	c, PI,PCMPEQW),
			DEFINE_OP(VCMPEQUW,	c, PI,PCMPEQD),
			DEFINE_OP(VCMPGTSB,	c, PI,PCMPGTB),
			DEFINE_OP(VCMPGTSH,	c, PI,PCMPGTW),
			DEFINE_OP(VCMPGTSW,	c, PI,PCMPGTD),
			DEFINE_OP(VREFP,	2, PS,RCP),
			DEFINE_OP(VRSQRTEFP,2, PS,RSQRT),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse2_##GEN_OP, }
			DEFINE_OP(VSEL,		vsel),
			DEFINE_OP(VSLDOI,	vsldoi),
			DEFINE_OP(VSPLTB,	vspltb),
			DEFINE_OP(VSPLTH,	vsplth),
			DEFINE_OP(VSPLTW,	vspltw),
			DEFINE_OP(VSPLTISB,	vspltisb),
			DEFINE_OP(VSPLTISH,	vspltish),
			DEFINE_OP(VSPLTISW,	vspltisw)
#undef DEFINE_OP
		};

		if (cpuinfo_check_sse2()) {
			for (int i = 0; i < sizeof(sse2_vector) / sizeof(sse2_vector[0]); i++)
				jit_info[sse2_vector[i].mnemo] = &sse2_vector[i];
		}

		// SSSE3 optimized handlers
		static const jit_info_t ssse3_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_ssse3_##GEN_OP, }
			DEFINE_OP(LVX,		lvx),
			DEFINE_OP(LVXL,		lvx),
			DEFINE_OP(STVX,		stvx),
			DEFINE_OP(STVXL,	stvx),
			DEFINE_OP(VPERM,	vperm)
#undef DEFINE_OP
		};

		if (cpuinfo_check_ssse3()) {
			for (int i = 0; i < sizeof(ssse3_vector) / sizeof(ssse3_vector[0]); i++)
				jit_info[ssse3_vector[i].mnemo] = &ssse3_vector[i];
		}
#endif

#if defined(__x86_64__) || defined(_M_X64)
		// lvx and stvx reach guest memory at VMBaseDiff plus a 32-bit
		// displacement: left to the generic code when it lies beyond
		if ((uintptr)VMBaseDiff > 0x7fff0000) {
			fprintf(stderr, "JIT: guest memory at %p is beyond 2 GB: lvx and stvx are not compiled\n", (void *)VMBaseDiff);
			jit_info[PPC_I(LVX)] = jit_info[PPC_I(LVXL)] = &jit_not_available;
			jit_info[PPC_I(STVX)] = jit_info[PPC_I(STVXL)] = &jit_not_available;
		}
#endif
	}

	return true;
}

// Dispatch mid-level code generators
bool powerpc_jit::gen_vector_1(int mnemo, int vD)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int))jit_info[mnemo]->handler))(mnemo, vD);
}

bool powerpc_jit::gen_vector_2(int mnemo, int vD, int vA, int vB)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int))jit_info[mnemo]->handler))(mnemo, vD, vA, vB);
}

bool powerpc_jit::gen_vector_3(int mnemo, int vD, int vA, int vB, int vC)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int, int))jit_info[mnemo]->handler))(mnemo, vD, vA, vB, vC);
}

bool powerpc_jit::gen_vector_compare(int mnemo, int vD, int vA, int vB, bool Rc)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int, bool))jit_info[mnemo]->handler))(mnemo, vD, vA, vB, Rc);
}


bool powerpc_jit::gen_not_available(int mnemo)
{
	return false;
}

bool powerpc_jit::gen_vector_generic_1(int mnemo, int vD)
{
	gen_load_ad_VD_VR(vD);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_2(int mnemo, int vD, int vA, int vB)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_3(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	gen_load_ad_V2_VR(vC);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_vector_generic_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_record_cr6_VD();
	return true;
}

bool powerpc_jit::gen_vector_generic_load(int mnemo, int vD, int rA, int rB)
{
	// NOTE: T0/VD are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	X86_VM_CHECK_T0(1);	// the op takes the aligned 16 bytes
	gen_load_vect_VD_T0(vD);
	return true;
}

bool powerpc_jit::gen_vector_generic_store(int mnemo, int vS, int rA, int rB)
{
	// NOTE: T0/VS are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	X86_VM_CHECK_T0(1);	// the op takes the aligned 16 bytes
	gen_store_vect_VS_T0(vS);
	return true;
}

bool powerpc_jit::gen_vector_generic_load_word(int mnemo, int vD, int rA, int rB)
{
	// NOTE: T0/VD are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_load_word_VD_T0(vD);
	return true;
}

bool powerpc_jit::gen_vector_generic_store_word(int mnemo, int vS, int rA, int rB)
{
	// NOTE: T0/VS are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_store_word_VS_T0(vS);
	return true;
}

#if PPC_PROFILE_REGS_USE
// XXX update reginfo[] counts for xPPC_GPR() accesses
static uint8 dummy_ppc_context[sizeof(powerpc_cpu)];
#define xPPC_CONTEXT	((powerpc_cpu *)dummy_ppc_context)
#else
#define xPPC_CONTEXT	((powerpc_cpu *)0)
#endif
#define xPPC_FIELD(M)	(((uintptr)&xPPC_CONTEXT->M) - (uintptr)xPPC_CONTEXT)
#define xPPC_GPR(N)		xPPC_FIELD(gpr(N))
#define xPPC_VR(N)		xPPC_FIELD(vr(N))
#define xPPC_CR			xPPC_FIELD(cr())
#define xPPC_VSCR		xPPC_FIELD(vscr())

#if defined(__i386__) || defined(__x86_64__)
/*
 *	X86 optimizations
 */

// mtvscr
bool powerpc_jit::gen_x86_mtvscr(int mnemo, int vD)
{
	gen_mov_32(x86_memory_operand(xPPC_VR(vD) + 3*4, REG_CPU_ID), REG_T0_ID);
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VSCR, REG_CPU_ID));
	return true;
}

// mfvscr
bool powerpc_jit::gen_x86_mfvscr(int mnemo, int vB)
{
	gen_xor_32(REG_T0_ID, REG_T0_ID);
	gen_mov_32(x86_memory_operand(xPPC_VSCR, REG_CPU_ID), REG_T1_ID);
#if SIZEOF_VOID_P == 8
	gen_mov_64(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 0*4, REG_CPU_ID));
#else
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 0*4, REG_CPU_ID));
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 1*4, REG_CPU_ID));
#endif
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 2*4, REG_CPU_ID));
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vB) + 3*4, REG_CPU_ID));
	return true;
}

// stfs and its kin. The precompiled store converts a value whose exponent
// is in single precision's denormal range (874 to 896, as in
// fp_store_single_convert) with the host's conversion, which raises the
// host's underflow and inexact flags; the FPSCR takes its exception bits
// from those flags, and a store sets none. Such a value takes the
// interpreter's store, which keeps the flags. This tests the same range as
// the op, from frS's upper word, and jumps when the value is in it. It
// returns the jump's end, for gen_x86_set_jump_target.
uint8 *powerpc_jit::gen_x86_jump_if_single_denormal(int frS)
{
	gen_mov_32(x86_memory_operand(xPPC_FIELD(fpr(frS)) + 4, REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(0x7ff00000), REG_T0_ID);
	gen_sub_32(x86_immediate_operand(874 << 20), REG_T0_ID);
	gen_cmp_32(x86_immediate_operand((896 - 874) << 20), REG_T0_ID);
	emit_8(0x0f);		// jbe rel32
	emit_8(0x80 | X86_CC_BE);
	emit_32(0);
	return code_ptr();
}

// lfs and its kin. The precompiled load widens the word with the host's
// conversion, which quiets a signalling NaN; the load keeps it signalling
// (fp_load_single_convert). This tests frD, as the op left it, for a NaN
// or an infinity (an exponent of all ones), from its upper word, and
// jumps when it is one, for the interpreter's load to run instead. It
// returns the jump's end, for gen_x86_set_jump_target.
uint8 *powerpc_jit::gen_x86_jump_if_fpr_nan(int frD)
{
	gen_mov_32(x86_memory_operand(xPPC_FIELD(fpr(frD)) + 4, REG_CPU_ID), REG_T0_ID);
	gen_add_32(REG_T0_ID, REG_T0_ID);	// The sign goes
	gen_cmp_32(x86_immediate_operand(0xffe00000), REG_T0_ID);
	emit_8(0x0f);		// jae rel32
	emit_8(0x80 | X86_CC_AE);
	emit_32(0);
	return code_ptr();
}

/*
 *  FP arithmetic: fadd, fsub, fmul, fdiv, fmadd, fmsub, fnmadd, fnmsub and
 *  their single-precision forms, without Rc.
 *
 *  The precompiled ops compute the result and leave the FPSCR alone but
 *  for the host's flags. This code does what the interpreter's usual case
 *  does (powerpc_cpu::execute_fp_arith), with the host's SSE2, or the x87
 *  where the interpreter's C uses it:
 *
 *  - a test of the FPSCR's enable bits: with OE or UE set, and with VE or
 *    ZE for some instructions (see below), the handler, before anything is
 *    computed;
 *  - the operands go into the record of the last operation that rounds
 *    (fp_last), which fpscr_sync() works FI and FR out from later; not
 *    when the next thing to touch the record or the FPSCR is another such
 *    instruction of the block, which leaves its own (keep_record false:
 *    powerpc_cpu::jit_fp_record_dead);
 *  - the operation, in double; a multiply-add as mathlib_fmadd has it on
 *    this host (on x86-64 rounded once with FMA3, else the product is
 *    rounded, then the sum, as on 32-bit x86);
 *  - a test of the result: a normal number above the least ones, and for
 *    the single forms one that is not halfway between two singles and
 *    whose rounding to single is between 2^-125 and 2^127;
 *  - FPRF: the result's bits are left in fp_fprf_bits, and PPC_FP_FPRF in
 *    the record's kind says so (powerpc_cpu::fprf_sync works FPRF out when
 *    it is needed). Reading the FPSCR here to change FPRF made every FP
 *    instruction wait for the store of the one before, which cost more
 *    than the rest of this code on processors that forward a store to a
 *    load in some cycles and not in none.
 *
 *  Any other result goes to the stub after the block's code. A zero goes
 *  on here from there: it is what the host computed, exact or not, as the
 *  handler would have it, and no invalid operation or zero divide gives
 *  one. The rest (a denormal, an infinity or a NaN, which is what every
 *  invalid operation and zero divide gives; a tiny or huge one) goes to
 *  the interpreter's handler,
 *  which computes the instruction again from its operands: frD is not yet
 *  written. A tie of a single form's add, subtract or multiply goes to a
 *  test in the stub first: with two single-precision operands close enough
 *  it is the exact result (fp_single_operands_exact), and goes on here.
 *  The flags the host raised here before the handler runs are ones the
 *  handler's own computation raises too (see the multiply-adds' test of
 *  VE).
 *
 *  eax and ecx are free between ops; xmm0 to xmm3 too.
 */

// Whether FP arithmetic is compiled this way. SS_JIT_FP_INLINE=0 goes back
// to the precompiled ops.
bool powerpc_jit::x86_fp_arith_inline()
{
#if PPC_ENABLE_FPU_EXCEPTIONS == 0
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("SS_JIT_FP_INLINE");
		on = !(e && e[0] == '0') && cpuinfo_check_sse2();
	}
	return on;
#else
	return false;
#endif
}

// OP xmm, disp(CPU), and with xmm the source (the op chooses)
#define X86_FP_XM(PREFIX, OP, XMM, DISP) do {			\
	emit_8(PREFIX); emit_8(0x0f); emit_8(OP);			\
	emit_8(0x80 | ((XMM) << 3) | 5); emit_32(DISP);		\
} while (0)
// OP xmmD, xmmS
#define X86_FP_XX(PREFIX, OP, XMMD, XMMS) do {			\
	emit_8(PREFIX); emit_8(0x0f); emit_8(OP);			\
	emit_8(0xc0 | ((XMMD) << 3) | (XMMS));				\
} while (0)
// A jcc rel32 with no target yet; gives the jump's end
#define X86_FP_JCC(CC, END) do {						\
	emit_8(0x0f); emit_8(0x80 | (CC)); emit_32(0);		\
	END = code_ptr();									\
} while (0)

void powerpc_jit::gen_x86_fp_arith(int mnemo, int frD, int frX, int frY, int frZ, bool keep_record, x86_fp_jumps &j)
{
	assert(REG_CPU_ID == 5);	// The CPU is at (%ebp) or (%rbp): no SIB byte, no REX
	const int32 fx = xPPC_FIELD(fpr(frX)), fy = xPPC_FIELD(fpr(frY)), fd = xPPC_FIELD(fpr(frD));
	const int32 fz = frZ >= 0 ? xPPC_FIELD(fpr(frZ)) : 0;
	const int32 rec = xPPC_FIELD(fp_last);
	const int32 rec_kind = rec + offsetof(ppc_fp_record, kind), rec_a = rec + offsetof(ppc_fp_record, a);
	const int32 rec_b = rec + offsetof(ppc_fp_record, b), rec_c = rec + offsetof(ppc_fp_record, c);
#if !defined(__x86_64__)
	const int32 tmp = xPPC_FIELD(codegen.reg_F3);
#endif
	const int32 fpscr = xPPC_FIELD(fpscr());
	const int32 fprf_bits = xPPC_FIELD(fp_fprf_bits);

	bool single = false, negate = false, madd = false;
	uint32 kind = 0;
	int sse_op = 0;
	switch (mnemo) {
	case PPC_I(FADDS):		single = true;
	case PPC_I(FADD):		kind = PPC_FP_ADD; sse_op = 0x58; break;
	case PPC_I(FSUBS):		single = true;
	case PPC_I(FSUB):		kind = PPC_FP_SUB; sse_op = 0x5c; break;
	case PPC_I(FMULS):		single = true;
	case PPC_I(FMUL):		kind = PPC_FP_MUL; sse_op = 0x59; break;
	case PPC_I(FDIVS):		single = true;
	case PPC_I(FDIV):		kind = PPC_FP_DIV; sse_op = 0x5e; break;
	case PPC_I(FMADDS):		single = true;
	case PPC_I(FMADD):		kind = PPC_FP_MADD; madd = true; break;
	case PPC_I(FMSUBS):		single = true;
	case PPC_I(FMSUB):		kind = PPC_FP_MSUB; madd = true; break;
	case PPC_I(FNMADDS):	single = true;
	case PPC_I(FNMADD):		kind = PPC_FP_MADD; madd = true; negate = true; break;
	case PPC_I(FNMSUBS):	single = true;
	case PPC_I(FNMSUB):		kind = PPC_FP_MSUB; madd = true; negate = true; break;
	default:				abort();
	}
	j.n_slow = 0;
	j.tie = j.tie_back = NULL;
	j.range = j.range_back = NULL;
	j.kind = kind;
	j.fx = fx;
	j.fy = fy;

	// An enabled exception (VE 0x80, ZE 0x10) leaves frD and FPRF as they
	// were, which the handler does.
	// - Without a record, FPRF "as it was" is what the instruction before
	//   left, and that one may have left none either: with VE or ZE set
	//   every such instruction takes the handler, which leaves it all.
	// - A multiply-add's product here could raise host flags before an
	//   invalid operation that VE makes leave them as they are (the other
	//   operations raise only the host's invalid flag, which stands for
	//   nothing, in such a case). FMA3 raises none for the product, but
	//   takes the handler too.
	// An enabled overflow or underflow (OE 0x40, UE 0x20) delivers an
	// adjusted result, which the handler works out; the flags of a
	// computation here would stand in the FPSCR for the adjusted one's, so
	// with either set every instruction goes there first (fp_deliver_adjusted).
	// The FPSCR is not written in line, so the test waits for no store.
	emit_8(0xf6); emit_8(0x85); emit_32(fpscr);
	emit_8(PPC_FPSCR_OE | PPC_FPSCR_UE | (!keep_record ? 0x90 : madd ? 0x80 : 0));	// testb $OE|UE(|VE|ZE),fpscr
	X86_FP_JCC(X86_CC_NE, j.slow[j.n_slow++]);	// jne slow

	// The operands; with a record, their copy in it. The record's kind is
	// written only once the result is known to be the usual case; the
	// handler writes a whole record of its own.
	if (keep_record) {
		X86_FP_XM(0xf2, 0x10, 0, fx);			// movsd fx,%xmm0
		X86_FP_XM(0xf2, 0x10, 1, fy);			// movsd fy,%xmm1
		X86_FP_XM(0xf2, 0x11, 0, rec_a);		// movsd %xmm0,rec.a
		X86_FP_XM(0xf2, 0x11, 1, rec_b);		// movsd %xmm1,rec.b
		if (madd) {
			X86_FP_XM(0xf2, 0x10, 2, fz);		// movsd fz,%xmm2
			X86_FP_XM(0xf2, 0x11, 2, rec_c);	// movsd %xmm2,rec.c
		}
	}
	if (madd) {
		// x * y +- z as mathlib_fmadd has it on this host: on x86-64
		// rounded once, by the FMA3 instruction, or each step rounded to
		// double where there is no FMA3 (ppc-translate.cpp leaves the
		// multiply-adds to the handler when it does them with fma()); on
		// 32-bit x86 the compiler's x87 code, which rounds the product to
		// 64 bits and the sum to double
#if defined(__x86_64__)
		assert(mathlib_fmadd_way() != MATHLIB_FMA_LIBM);
		if (mathlib_fmadd_way() == MATHLIB_FMA_FMA3) {
			// Three-byte VEX: 0F38 map, no register above xmm7; W1
			// (double), 66, and vvvv the second source, inverted
			if (keep_record) {
				// vfmadd213sd %xmm2,%xmm1,%xmm0: xmm0 = xmm1 * xmm0 + xmm2 (vfmsub213sd: - xmm2)
				emit_8(0xc4); emit_8(0xe2); emit_8(0xf1);
				emit_8(kind == PPC_FP_MADD ? 0xa9 : 0xab); emit_8(0xc2);
			}
			else {
				X86_FP_XM(0xf2, 0x10, 0, fx);		// movsd fx,%xmm0
				X86_FP_XM(0xf2, 0x10, 2, fz);		// movsd fz,%xmm2
				// vfmadd132sd fy,%xmm2,%xmm0: xmm0 = xmm0 * fy + xmm2 (vfmsub132sd: - xmm2)
				emit_8(0xc4); emit_8(0xe2); emit_8(0xe9);
				emit_8(kind == PPC_FP_MADD ? 0x99 : 0x9b); emit_8(0x85); emit_32(fy);
			}
		}
		else if (keep_record) {
			X86_FP_XX(0xf2, 0x59, 0, 1);		// mulsd %xmm1,%xmm0
			X86_FP_XX(0xf2, kind == PPC_FP_MADD ? 0x58 : 0x5c, 0, 2);	// addsd %xmm2,%xmm0, or subsd
		}
		else {
			X86_FP_XM(0xf2, 0x10, 0, fx);		// movsd fx,%xmm0
			X86_FP_XM(0xf2, 0x59, 0, fy);		// mulsd fy,%xmm0
			X86_FP_XM(0xf2, kind == PPC_FP_MADD ? 0x58 : 0x5c, 0, fz);	// addsd fz,%xmm0, or subsd
		}
#else
		emit_8(0xdd); emit_8(0x85); emit_32(fx);	// fldl fx
		emit_8(0xdc); emit_8(0x8d); emit_32(fy);	// fmull fy
		emit_8(0xdc); emit_8(kind == PPC_FP_MADD ? 0x85 : 0xa5); emit_32(fz);	// faddl fz, or fsubl
		emit_8(0xdd); emit_8(0x9d); emit_32(tmp);	// fstpl tmp
		X86_FP_XM(0xf2, 0x10, 0, tmp);			// movsd tmp,%xmm0
#endif
	}
	else if (keep_record)
		X86_FP_XX(0xf2, sse_op, 0, 1);			// addsd %xmm1,%xmm0 (or sub, mul, div)
	else {
		X86_FP_XM(0xf2, 0x10, 0, fx);			// movsd fx,%xmm0
		X86_FP_XM(0xf2, sse_op, 0, fy);			// addsd fy,%xmm0 (or sub, mul, div)
	}

	if (single) {
		// A tie between two singles: the low 29 bits are 0x10000000
		X86_FP_XX(0x66, 0x7e, 0, 0);			// movd %xmm0,%eax
		emit_8(0x25); emit_32(0x1fffffff);		// and $0x1fffffff,%eax
		emit_8(0x3d); emit_32(0x10000000);		// cmp $0x10000000,%eax
		if (kind == PPC_FP_ADD || kind == PPC_FP_SUB || kind == PPC_FP_MUL) {
			X86_FP_JCC(X86_CC_E, j.tie);		// je tie
			j.tie_back = code_ptr();
		}
		else
			X86_FP_JCC(X86_CC_E, j.slow[j.n_slow++]);	// je slow
	}

	if (single) {
		// Rounded to single, in %xmm1, and that one's exponent: 2 to 253,
		// tested as exponent + 2 having a bit above its low two (254 and
		// 255 carry out of the field). The interpreter's usual case tests
		// the double's exponent, for the same numbers but those that round
		// across the ends. A conversion that is not used may raise the
		// host's overflow, underflow and inexact flags: the handler's own
		// rounding of the same number then raises them too.
		// (cvtsd2ss keeps the upper part of its destination, and so waits
		// for it: cleared first, or each conversion waits for the last)
		X86_FP_XX(0x66, 0xef, 1, 1);				// pxor %xmm1,%xmm1
		X86_FP_XX(0xf2, 0x5a, 1, 0);				// cvtsd2ss %xmm0,%xmm1
		X86_FP_XX(0x66, 0x7e, 1, 0);				// movd %xmm1,%eax
		emit_8(0x05); emit_32(0x01000000);			// add $0x01000000,%eax
		emit_8(0xa9); emit_32(0x7e000000);			// test $0x7e000000,%eax
		X86_FP_JCC(X86_CC_E, j.range);				// je range
		j.range_back = code_ptr();
		X86_FP_XX(0xf3, 0x5a, 0, 1);				// cvtss2sd %xmm1,%xmm0
	}
	else {
		// The exponent, from the top 16 bits: 3 to 0x7fe, tested as
		// exponent + 1 having a bit above its low two (0x7ff + 1 carries
		// out of the field); the interpreter's usual case takes 2 as well,
		// which the handler then does.
		emit_8(0x66); emit_8(0x0f); emit_8(0xc5); emit_8(0xc0); emit_8(3);	// pextrw $3,%xmm0,%eax
		emit_8(0x83); emit_8(0xc0); emit_8(0x10);	// add $0x10,%eax
		emit_8(0xa9); emit_32(0x7fc0);				// test $0x7fc0,%eax
		X86_FP_JCC(X86_CC_E, j.range);				// je range
		j.range_back = code_ptr();
	}
	if (negate) {
		X86_FP_XX(0x66, 0x76, 3, 3);			// pcmpeqd %xmm3,%xmm3
		emit_8(0x66); emit_8(0x0f); emit_8(0x73); emit_8(0xf3); emit_8(63);	// psllq $63,%xmm3
		X86_FP_XX(0x66, 0x57, 0, 3);			// xorpd %xmm3,%xmm0
	}
	if (keep_record) {
		emit_8(0xc7); emit_8(0x85); emit_32(rec_kind);
		emit_32(kind | (single ? PPC_FP_SINGLE : 0) | PPC_FP_FPRF);	// movl $kind,rec.kind
	}
	X86_FP_XM(0xf2, 0x11, 0, fd);				// movsd %xmm0,fd
	// FPRF: left to fprf_sync(), with the result's bits
	if (keep_record)
		X86_FP_XM(0xf2, 0x11, 0, fprf_bits);	// movsd %xmm0,fp_fprf_bits
}

// The stub's own part: the test of a tie, which goes back into the
// compiled code or falls into what follows; the slow jumps land on what
// follows too, which is the call of the interpreter's handler.
void powerpc_jit::gen_x86_fp_stub(const x86_fp_jumps &j)
{
	uint8 *fail[6];
	int n_fail = 0;
	if (j.tie) {
		gen_x86_set_jump_target(j.tie);
		// fp_single_operands_exact: two singles, neither zero or denormal,
		// and for a sum or difference, exponents 28 apart at most. The
		// operands are still in their registers: frD is not yet written.
		emit_8(0x8b); emit_8(0x85); emit_32(j.fx);		// mov fx,%eax
		emit_8(0x0b); emit_8(0x85); emit_32(j.fy);		// or fy,%eax
		emit_8(0xa9); emit_32(0x1fffffff);				// test $0x1fffffff,%eax
		X86_FP_JCC(X86_CC_NE, fail[n_fail++]);			// jne handler
		emit_8(0x8b); emit_8(0x85); emit_32(j.fx + 4);	// mov fx+4,%eax
		emit_8(0x8b); emit_8(0x8d); emit_32(j.fy + 4);	// mov fy+4,%ecx
		emit_8(0xc1); emit_8(0xe8); emit_8(20);			// shr $20,%eax
		emit_8(0xc1); emit_8(0xe9); emit_8(20);			// shr $20,%ecx
		emit_8(0x25); emit_32(0x7ff);					// and $0x7ff,%eax
		X86_FP_JCC(X86_CC_E, fail[n_fail++]);			// je handler
		emit_8(0x81); emit_8(0xe1); emit_32(0x7ff);		// and $0x7ff,%ecx
		X86_FP_JCC(X86_CC_E, fail[n_fail++]);			// je handler
		if (j.kind != PPC_FP_MUL) {
			emit_8(0x29); emit_8(0xc8);					// sub %ecx,%eax
			emit_8(0x83); emit_8(0xc0); emit_8(28);		// add $28,%eax
			emit_8(0x83); emit_8(0xf8); emit_8(56);		// cmp $56,%eax
			X86_FP_JCC(X86_CC_A, fail[n_fail++]);		// ja handler
		}
		gen_x86_jump(j.tie_back);
	}
	if (j.range) {
		// A zero of either sign compares equal to zero; a NaN is unordered
		gen_x86_set_jump_target(j.range);
		X86_FP_XX(0x66, 0x57, 3, 3);					// xorpd %xmm3,%xmm3
		X86_FP_XX(0x66, 0x2e, 0, 3);					// ucomisd %xmm3,%xmm0
		X86_FP_JCC(X86_CC_NE, fail[n_fail++]);			// jne handler
		X86_FP_JCC(X86_CC_P, fail[n_fail++]);			// jp handler
		gen_x86_jump(j.range_back);
	}
	for (int i = 0; i < n_fail; i++)
		gen_x86_set_jump_target(fail[i]);
	for (int i = 0; i < j.n_slow; i++)
		gen_x86_set_jump_target(j.slow[i]);
}

#undef X86_FP_XM
#undef X86_FP_XX
#undef X86_FP_JCC

#if defined(__i386__)
// fabs, fneg and fnabs on the register's bits. The precompiled ops go
// through the x87, whose load of a double quiets a signalling NaN; these
// copy frB and change its sign only, as the interpreter does (fp_bits_op).
void powerpc_jit::gen_x86_fp_sign(int mnemo, int frD, int frB)
{
	const int32 fb = xPPC_FIELD(fpr(frB)), fd = xPPC_FIELD(fpr(frD));
	emit_8(0x8b); emit_8(0x85); emit_32(fb);		// mov fb,%eax
	emit_8(0x8b); emit_8(0x8d); emit_32(fb + 4);	// mov fb+4,%ecx
	switch (mnemo) {
	case PPC_I(FABS):	emit_8(0x81); emit_8(0xe1); emit_32(0x7fffffff); break;	// and $0x7fffffff,%ecx
	case PPC_I(FNABS):	emit_8(0x81); emit_8(0xc9); emit_32(0x80000000); break;	// or $0x80000000,%ecx
	case PPC_I(FNEG):	emit_8(0x81); emit_8(0xf1); emit_32(0x80000000); break;	// xor $0x80000000,%ecx
	}
	emit_8(0x89); emit_8(0x85); emit_32(fd);		// mov %eax,fd
	emit_8(0x89); emit_8(0x8d); emit_32(fd + 4);	// mov %ecx,fd+4
}
#endif

// A jump to TARGET, or with none, one whose target gen_x86_set_jump_target
// sets later. It returns the jump's end.
uint8 *powerpc_jit::gen_x86_jump(uint8 *target)
{
	emit_8(0xe9);		// jmp rel32
	emit_32(0);
	uint8 *jump_end = code_ptr();
	if (target) {
		const int32 offset = (int32)(target - jump_end);
		memcpy(jump_end - 4, &offset, 4);
	}
	return jump_end;
}

// Point the jump that ends at JUMP_END here
void powerpc_jit::gen_x86_set_jump_target(uint8 *jump_end)
{
	const int32 offset = (int32)(code_ptr() - jump_end);
	memcpy(jump_end - 4, &offset, 4);
}

#if PPC_JIT_X86_VM_CHECK
// macOS on x86-64. A guest address is the host address there, except in
// three places that vm_do_get_real_address (vm.hpp) moves: the first 12 KB,
// which are in gZeroPage (the host cannot map its page zero), and the
// kernel pages at 0x5fffe000 and 0x68ffe000 (gKernelData2, gKernelData).
// The precompiled load and store ops test for them (patch_jit.pl's
// TRANS_RAX and TRANS_RDX). The accesses that do not (lvx and stvx here,
// and the precompiled lmw, stmw, lwarx, stwcx, dcbz and the generic vector
// load and store: ppc-translate.cpp) make this test first. An address from
// 0x3000 up whose BYTES bytes end at or below 0x5fffe000 falls through, to
// the access; any other address jumps, to the interpreter's handler, which
// moves it or not as vm.hpp does. One unsigned compare covers both ends:
//
//   lea -0x3000(%T), %eax
//   cmp $(0x5fffe000 - 0x3000 - BYTES + 1), %eax
//   jae stub
//
// T is T0, or T1 if T1. A BYTES of 1 also does for an access to the
// aligned line that holds the address, of a size that divides 0x3000
// (dcbz's 32 bytes, the vector ops' 16). It returns the jump's end, for
// the stub (ppc-translate.cpp, interp_stubs). Addresses from 0x5fffe000
// up that are neither kernel page also take the stub, which is right but
// slower; nothing the guest uses much is there.
uint8 *powerpc_jit::gen_x86_jump_if_vm_moved(bool t1, uint32 bytes)
{
	const uint32 low = 0x3000, high = 0x5fffe000;
	gen_lea_32(x86_memory_operand(-(int32)low, t1 ? REG_T1_ID : REG_T0_ID), X86_EAX);
	gen_cmp_32(x86_immediate_operand(high - low - bytes + 1), X86_EAX);
	emit_8(0x0f);		// jae rel32
	emit_8(0x80 | X86_CC_AE);
	emit_32(0);
	return code_ptr();
}

#endif

// lvx, lvxl
bool powerpc_jit::gen_x86_lvx(int mnemo, int vD, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	X86_VM_CHECK_T0(16);
#if SIZEOF_VOID_P == 8
	gen_mov_64(vm_memory_operand(0, REG_T0_ID), REG_T1_ID);
	gen_mov_64(vm_memory_operand(8, REG_T0_ID), REG_T2_ID);
	gen_bswap_64(REG_T1_ID);
	gen_bswap_64(REG_T2_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T1_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T2_ID);
	gen_mov_64(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 0, REG_CPU_ID));
	gen_mov_64(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 8, REG_CPU_ID));
#else
	gen_mov_32(vm_memory_operand(0*4, REG_T0_ID), REG_T1_ID);
	gen_mov_32(vm_memory_operand(1*4, REG_T0_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 0*4, REG_CPU_ID));
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 1*4, REG_CPU_ID));
	gen_mov_32(vm_memory_operand(2*4, REG_T0_ID), REG_T1_ID);
	gen_mov_32(vm_memory_operand(3*4, REG_T0_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 2*4, REG_CPU_ID));
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 3*4, REG_CPU_ID));
#endif
	return true;
}

// stvx, stvxl
bool powerpc_jit::gen_x86_stvx(int mnemo, int vS, int rA, int rB)
{
	// NOTE: primitive scheduling
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
#if SIZEOF_VOID_P == 8
	gen_mov_64(x86_memory_operand(xPPC_VR(vS) + 0, REG_CPU_ID), REG_T1_ID);
	gen_mov_64(x86_memory_operand(xPPC_VR(vS) + 8, REG_CPU_ID), REG_T2_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_bswap_64(REG_T1_ID);
	gen_bswap_64(REG_T2_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	X86_VM_CHECK_T0(16);
	gen_rol_64(x86_immediate_operand(32), REG_T1_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T2_ID);
	gen_mov_64(REG_T1_ID, vm_memory_operand(0, REG_T0_ID));
	gen_mov_64(REG_T2_ID, vm_memory_operand(8, REG_T0_ID));
#else
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 0*4, REG_CPU_ID), REG_T1_ID);
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 1*4, REG_CPU_ID), REG_T2_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	X86_VM_CHECK_T0(16);
	gen_mov_32(REG_T1_ID, vm_memory_operand(0*4, REG_T0_ID));
	gen_mov_32(REG_T2_ID, vm_memory_operand(1*4, REG_T0_ID));
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 2*4, REG_CPU_ID), REG_T1_ID);
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 3*4, REG_CPU_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, vm_memory_operand(2*4, REG_T0_ID));
	gen_mov_32(REG_T2_ID, vm_memory_operand(3*4, REG_T0_ID));
#endif
	return true;
}

/*
 *	MMX optimizations
 */

// Generic MMX arith
bool powerpc_jit::gen_mmx_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	gen_op_emms();
	return true;
}

// MMX comparison
bool powerpc_jit::gen_mmx_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_mmx_arith_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_record_cr6_VD();
	return true;
}

/*
 *	SSE optimizations
 */

// Record CR6 (vD contains the result of the CMP instruction)
void powerpc_jit::gen_sse_record_cr6(int vD)
{
	// NOTE: %ecx & %edx are caller saved registers and not static allocated at this time
	assert(REG_T2_ID != (int)X86_ECX && REG_T2_ID != (int)X86_EDX);
	gen_xor_32(X86_ECX, X86_ECX);										// xor %t0,%t0
	gen_xor_32(X86_EDX, X86_EDX);										// xor %t1,%t1
	gen_insn(X86_INSN_SSE_PS, X86_SSE_MOVMSK, vD, REG_T2_ID);			// movmskps %v0,%t2
	gen_cmp_32(x86_immediate_operand(0), REG_T2_ID);					// cmp $0,%t2
	gen_setcc(X86_CC_Z, X86_CL);										// sete %t0
	gen_cmp_32(x86_immediate_operand(0xf), REG_T2_ID);					// cmp $0xf,%t1
	gen_setcc(X86_CC_E, X86_DL);										// sete %t1
	gen_lea_32(x86_memory_operand(0, X86_ECX, X86_EDX, 4), REG_T2_ID);	// %t2 = %t0 + %t1*4
	gen_mov_32(x86_memory_operand(xPPC_CR, REG_CPU_ID), X86_ECX);		// mov $xPPC_CR(%cpu),%t0
	gen_shl_32(x86_immediate_operand(5), REG_T2_ID);					// %t2 holds new cr6
	gen_and_32(x86_immediate_operand(0xffffff0f), X86_ECX);				// and $0xffffff0f,%t0
	gen_or_32(X86_ECX, REG_T2_ID);										// or %t0,%t2
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_CR, REG_CPU_ID));		// mov %t0,$xPPC_CR(%cpu)
}

// Generic SSE arith
bool powerpc_jit::gen_sse_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	const uint16 insn = jit_info[mnemo]->o.value;
	gen_insn(insn >> 8, insn & 0xff, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// Generic SSE arith with swapped operands (ANDPS)
bool powerpc_jit::gen_sse_arith_s(int mnemo, int vD, int vA, int vB)
{
	return gen_sse_arith_2(mnemo, vD, vB, vA);
}

// SSE comparison (CMPPS)
bool powerpc_jit::gen_sse_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	// NOTE: this uses swapped operands for GT, GE (no change for EQ)
	gen_movaps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_cmpps(jit_info[mnemo]->o.value, x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	if (Rc)
		gen_sse_record_cr6(REG_V0_ID);
	return true;
}

// vmaddfp
bool powerpc_jit::gen_sse_vmaddfp(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_mulps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_addps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vnmsubfp
bool powerpc_jit::gen_sse_vnmsubfp(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_xorps(REG_V1_ID, REG_V1_ID);
	gen_mulps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_subps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_subps(REG_V0_ID, REG_V1_ID);
	gen_movaps(REG_V1_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsel
bool powerpc_jit::gen_sse_vsel(int mnemo, int vD, int vA, int vB, int vC)
{
	// NOTE: simplified into (vB & vC) | (vA & ~vC)
	gen_movaps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_movaps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V2_ID);
	gen_andps(REG_V0_ID, REG_V1_ID);
	gen_andnps(REG_V2_ID, REG_V0_ID);
	gen_orps(REG_V1_ID, REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	SSE2 optimizations
 */

// Record CR6 (vD contains the result of the CMP instruction)
void powerpc_jit::gen_sse2_record_cr6(int vD)
{
	// NOTE: %ecx & %edx are caller saved registers and not static allocated at this time
	assert(REG_T2_ID != (int)X86_ECX && REG_T2_ID != (int)X86_EDX);
	gen_xor_32(X86_ECX, X86_ECX);										// xor %t0,%t0
	gen_xor_32(X86_EDX, X86_EDX);										// xor %t1,%t1
	gen_pmovmskb(vD, REG_T2_ID);										// pmovmskb %v0,%t2
	gen_cmp_32(x86_immediate_operand(0), REG_T2_ID);					// cmp $0,%t2
	gen_setcc(X86_CC_Z, X86_CL);										// sete %t0
	gen_cmp_32(x86_immediate_operand(0xffff), REG_T2_ID);				// cmp $0xffff,%t1
	gen_setcc(X86_CC_E, X86_EDX);										// sete %t1
	gen_lea_32(x86_memory_operand(0, X86_ECX, X86_EDX, 4), REG_T2_ID);	// %t2 = %t0 + %t1*4
	gen_mov_32(x86_memory_operand(xPPC_CR, REG_CPU_ID), X86_ECX);		// mov $xPPC_CR(%cpu),%t0
	gen_shl_32(x86_immediate_operand(5), REG_T2_ID);					// %t2 holds new cr6
	gen_and_32(x86_immediate_operand(0xffffff0f), X86_ECX);				// and $0xffffff0f,%t0
	gen_or_32(X86_ECX, REG_T2_ID);										// or %t0,%t2
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_CR, REG_CPU_ID));		// mov %t0,$xPPC_CR(%cpu)
}

// Generic SSE2 arith
bool powerpc_jit::gen_sse2_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	const uint16 insn = jit_info[mnemo]->o.value;
	gen_insn(insn >> 8, insn & 0xff, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// Generic SSE2 arith with swapped operands (PANDN)
bool powerpc_jit::gen_sse2_arith_s(int mnemo, int vD, int vA, int vB)
{
	return gen_sse2_arith_2(mnemo, vD, vB, vA);
}

// SSE2 comparison (PCMPEQ, PCMPGT)
bool powerpc_jit::gen_sse2_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_sse2_arith_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_sse2_record_cr6(REG_V0_ID);
	return true;
}

// vsldoi
bool powerpc_jit::gen_sse2_vsldoi(int mnemo, int vD, int vA, int vB, int SH)
{
	// Optimize out vsldoi vX,vX,vB,0
	if (SH == 0 && vA == vD)
		return true;

	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	if (SH) {
		gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V0_ID, REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V1_ID, REG_V1_ID);
		gen_pslldq(x86_immediate_operand(SH), REG_V0_ID);
		gen_psrldq(x86_immediate_operand(16 - SH), REG_V1_ID);
		gen_por(REG_V1_ID, REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V0_ID, REG_V0_ID);
	}
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsel
bool powerpc_jit::gen_sse2_vsel(int mnemo, int vD, int vA, int vB, int vC)
{
	// NOTE: simplified into (vB & vC) | (vA & ~vC)
	gen_movdqa(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V2_ID);
	gen_pand(REG_V0_ID, REG_V1_ID);
	gen_pandn(REG_V2_ID, REG_V0_ID);
	gen_por(REG_V1_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	Vector splat instructions
 *
 *  Reference: "Optimizing subroutines in assembly language", Agner, table 13.6
 */

void powerpc_jit::gen_sse2_vsplat(int vD, int rValue)
{
	gen_movd_lx(rValue, REG_V0_ID);
	gen_pshufd(x86_immediate_operand(0), REG_V0_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
}

// vspltisb
bool powerpc_jit::gen_sse2_vspltisb(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(14), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(2), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		gen_packsswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = ((uint8)SIMM) * 0x01010101u;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
		break;
	}
	return true;
}

// vspltish
bool powerpc_jit::gen_sse2_vspltish(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(14), REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(2), REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = ((uint16)SIMM) * 0x10001u;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
		break;
	}
	return true;
}

// vspltisw
bool powerpc_jit::gen_sse2_vspltisw(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		gen_pslld(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(30), REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		gen_pslld(x86_immediate_operand(2), REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_pslld(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = SIMM;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
	}
	return true;
}

// vspltb
bool powerpc_jit::gen_sse2_vspltb(int mnemo, int vD, int UIMM, int vB)
{
	const int N = ev_mixed::byte_element(UIMM & 15);
	gen_mov_zx_8_32(x86_memory_operand(xPPC_VR(vB) + N * 1, REG_CPU_ID), REG_T0_ID);
	gen_imul_32(x86_immediate_operand(0x01010101), REG_T0_ID, REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

// vsplth
bool powerpc_jit::gen_sse2_vsplth(int mnemo, int vD, int UIMM, int vB)
{
	const int N = ev_mixed::half_element(UIMM & 7);
	gen_mov_zx_16_32(x86_memory_operand(xPPC_VR(vB) + N * 2, REG_CPU_ID), REG_T0_ID);
	gen_imul_32(x86_immediate_operand(0x10001), REG_T0_ID, REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

// vspltw
bool powerpc_jit::gen_sse2_vspltw(int mnemo, int vD, int UIMM, int vB)
{
	const int N = UIMM & 3;
	gen_mov_32(x86_memory_operand(xPPC_VR(vB) + N * 4, REG_CPU_ID), REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

/*
 *	SSSE3 optimizations
 */

uintptr powerpc_jit::gen_ssse3_vswap_mask(void)
{
	// We must get the following bytes in memory
	// 0x3 0x2 0x1 0x0 0x7 0x6 0x5 0x4 0xb 0xa 0x9 0x8 0xf 0xe 0xd 0xc
	static uintptr control_mask = 0;
	if (control_mask == 0) {
		static const uint8 value[16] = {
			0x03, 0x02, 0x01, 0x00, 0x07, 0x06, 0x05, 0x04,
			0x0b, 0x0a, 0x09, 0x08, 0x0f, 0x0e, 0x0d, 0x0c
		};
		control_mask = (uintptr)copy_data(value, sizeof(value));
	}
	return control_mask;
}

// lvx, lvxl
bool powerpc_jit::gen_ssse3_lvx(int mnemo, int vD, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	X86_VM_CHECK_T0(16);

	x86_memory_operand vswapmask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(vm_memory_operand(0, REG_T0_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, vswapmask, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// stvx, stvxl
bool powerpc_jit::gen_ssse3_stvx(int mnemo, int vS, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	X86_VM_CHECK_T0(16);

	x86_memory_operand vswapmask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(x86_memory_operand(xPPC_VR(vS), REG_CPU_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, vswapmask, REG_V0_ID);
	gen_movdqa(REG_V0_ID, vm_memory_operand(0, REG_T0_ID));
	return true;
}

// vperm
bool powerpc_jit::gen_ssse3_vperm(int mnemo, int vD, int vA, int vB, int vC)
{
	static uintptr zero_mask = 0;
	if (zero_mask == 0) {
		static const uint8 value[16] = {
			0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
			0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
		};
		zero_mask = (uintptr)copy_data(value, sizeof(value));
	}

	static uintptr index_mask = 0;
	if (index_mask == 0) {
		static const uint8 value[16] = {
			0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f,
			0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f
		};
		index_mask = (uintptr)copy_data(value, sizeof(value));
	};

	/*
	 * PROP_IMSB(T) = T.index|most significant bit of T.index (T.bit0 = T.bit3)
	 * --> used to handle one vector at a time
	 *
	 * T.A = PSHUFB(PROP_IMSB(vC & IndexMask), vA);
	 * T.B = PSHUFB(PROP_IMSB(vC & IndexMaxk) ^ ZeroMask, vB);
	 * vD = T.A | T.B
	 */
	x86_memory_operand swap_mask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V2_ID);
	gen_movdqa(swap_mask, REG_V3_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_pand(x86_memory_operand(index_mask, X86_NOREG), REG_V2_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V2_ID);
	gen_movdqa(REG_V2_ID, REG_V1_ID);
	gen_psllq(x86_immediate_operand(3), REG_V2_ID);
	gen_pand(x86_memory_operand(zero_mask, X86_NOREG), REG_V2_ID);
	gen_por(REG_V2_ID, REG_V1_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V2_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V1_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V2_ID);
	gen_pxor(x86_memory_operand(zero_mask, X86_NOREG), REG_V1_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V1_ID, REG_V2_ID);
	gen_por(REG_V2_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}
#endif

#endif //ENABLE_DYNGEN
