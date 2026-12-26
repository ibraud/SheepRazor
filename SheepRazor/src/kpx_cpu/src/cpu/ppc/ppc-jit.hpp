/*
 *  ppc-jit.hpp - PowerPC dynamic translation (mid-level)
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

#ifndef PPC_JIT_H
#define PPC_JIT_H

#include "sysdeps.h"
#include "cpu/ppc/ppc-dyngen.hpp"

// macOS on x86-64: guest addresses are host addresses, except for the
// guest's first 12 KB and its two kernel pages, which vm.hpp moves
// (vm_do_get_real_address). The accesses the dyngen JIT makes without the
// precompiled ops' test for them test first (ppc-jit.cpp,
// gen_x86_jump_if_vm_moved). -DPPC_JIT_X86_VM_CHECK=1 builds the test on
// another x86-64 host too, to run it on real x86 hardware: there it sends
// those addresses to the interpreter, which gives the same results, slower.
#ifndef PPC_JIT_X86_VM_CHECK
#if defined(__APPLE__) && defined(__x86_64__)
#define PPC_JIT_X86_VM_CHECK 1
#else
#define PPC_JIT_X86_VM_CHECK 0
#endif
#endif

struct powerpc_jit
	: public powerpc_dyngen
{
	// Default constructor
	powerpc_jit(dyngen_cpu_base cpu);

	// Initialization
	bool initialize(void);

	bool gen_vector_1(int mnemo, int vD);
	bool gen_vector_2(int mnemo, int vD, int vA, int vB);
	bool gen_vector_3(int mnemo, int vD, int vA, int vB, int vC);
	bool gen_vector_compare(int mnemo, int vD, int vA, int vB, bool Rc);

#if defined(__i386__) || defined(__x86_64__)
	// stfs and its kin: a test that sends a value in single precision's
	// denormal range to the interpreter's store, and the jumps around it
	uint8 *gen_x86_jump_if_single_denormal(int frS);
	uint8 *gen_x86_jump_if_fpr_nan(int frD);
	uint8 *gen_x86_jump(uint8 *target = NULL);
	void gen_x86_set_jump_target(uint8 *jump_end);

#if PPC_JIT_X86_VM_CHECK
	// macOS on x86-64: a test that sends an access to the places vm.hpp
	// moves to the interpreter's handler (ppc-jit.cpp), and the jump that
	// lvx, stvx and the generic vector load and store left for it
	uint8 *gen_x86_jump_if_vm_moved(bool t1, uint32 bytes);
	static uint8 *take_x86_vm_jump(void);
#endif

	// FP arithmetic with the FPSCR's record, compiled here and not from a
	// precompiled op (ppc-jit.cpp, gen_x86_fp_arith). The jumps it leaves
	// for the stub that gen_x86_fp_stub puts after the block's code.
	struct x86_fp_jumps {
		uint8 *slow[3];		// the ends of the jumps to the interpreter's handler
		int n_slow;
		uint8 *tie;			// the end of the jump to the test of a tie, or NULL
		uint8 *tie_back;	// where a tie that is the exact result goes on
		uint8 *range;		// the end of the jump for a result that is no usual number
		uint8 *range_back;	// where such a result that is a zero goes on
		uint32 kind;		// PPC_FP_*
		int32 fx, fy;		// where the first two operands are, from the CPU
	};
	enum {
		X86_FP_STUB_BYTES = 96,		// gen_x86_fp_stub's code for a tie (83 bytes), at most
		X86_FP_STUB_ZERO_BYTES = 28	// and for a zero (25 bytes), which every stub has
	};
	static bool x86_fp_arith_inline();
	void gen_x86_fp_arith(int mnemo, int frD, int frX, int frY, int frZ, bool keep_record, x86_fp_jumps &j);
	void gen_x86_fp_stub(const x86_fp_jumps &j);
#if defined(__i386__)
	void gen_x86_fp_sign(int mnemo, int frD, int frB);
#endif
#endif

private:
	// Mid-level code generator info
	typedef bool (powerpc_jit::*gen_handler_t)(int, bool);
	typedef void (powerpc_dyngen::*dyngen_handler_t)(void);
	union jit_option_t {
		jit_option_t() { }
		uintptr value;
		jit_option_t(uintptr v) : value(v) { }
		dyngen_handler_t dyngen_handler;
		jit_option_t(dyngen_handler_t const & h) : dyngen_handler(h) { }
	};
	struct jit_info_t {
		int mnemo;
		gen_handler_t handler;
		jit_option_t o;
	};
	static const jit_info_t *jit_info[];

private:
	bool gen_not_available(int mnemo);
	bool gen_vector_generic_1(int mnemo, int vD);
	bool gen_vector_generic_2(int mnemo, int vD, int vA, int vB);
	bool gen_vector_generic_3(int mnemo, int vD, int vA, int vB, int vC);
	bool gen_vector_generic_c(int mnemo, int vD, int vA, int vB, bool Rc);
	bool gen_vector_generic_load(int mnemo, int vD, int rA, int rB);
	bool gen_vector_generic_store(int mnemo, int vS, int rA, int rB);
	bool gen_vector_generic_load_word(int mnemo, int vD, int rA, int rB);
	bool gen_vector_generic_store_word(int mnemo, int vS, int rA, int rB);

#if defined(__i386__) || defined(__x86_64__)
	bool gen_x86_lvx(int mnemo, int vD, int rA, int rB);
	bool gen_x86_lvewx(int mnemo, int vD, int rA, int rB);
	bool gen_x86_stvx(int mnemo, int vS, int rA, int rB);
	bool gen_x86_stvewx(int mnemo, int vS, int rA, int rB);
	bool gen_x86_mtvscr(int mnemo, int vD);
	bool gen_x86_mfvscr(int mnemo, int vB);
	bool gen_mmx_arith_2(int mnemo, int vD, int vA, int vB);
	bool gen_mmx_arith_c(int mnemo, int vD, int vA, int vB, bool Rc);
	void gen_sse_record_cr6(int vD);
	bool gen_sse_arith_2(int mnemo, int vD, int vA, int vB);
	bool gen_sse_arith_s(int mnemo, int vD, int vA, int vB);
	bool gen_sse_arith_c(int mnemo, int vD, int vA, int vB, bool Rc);
	bool gen_sse_vsel(int mnemo, int vD, int vA, int vB, int vC);
	bool gen_sse_vmaddfp(int mnemo, int vD, int vA, int vB, int vC);
	bool gen_sse_vnmsubfp(int mnemo, int vD, int vA, int vB, int vC);
	void gen_sse2_record_cr6(int vD);
	bool gen_sse2_arith_2(int mnemo, int vD, int vA, int vB);
	bool gen_sse2_arith_s(int mnemo, int vD, int vA, int vB);
	bool gen_sse2_arith_c(int mnemo, int vD, int vA, int vB, bool Rc);
	bool gen_sse2_vsel(int mnemo, int vD, int vA, int vB, int vC);
	bool gen_sse2_vsldoi(int mnemo, int vD, int vA, int vB, int SH);
	void gen_sse2_vsplat(int vD, int rValue);
	bool gen_sse2_vspltisb(int mnemo, int vD, int SIMM, int unused);
	bool gen_sse2_vspltish(int mnemo, int vD, int SIMM, int unused);
	bool gen_sse2_vspltisw(int mnemo, int vD, int SIMM, int unused);
	bool gen_sse2_vspltb(int mnemo, int vD, int UIMM, int vB);
	bool gen_sse2_vsplth(int mnemo, int vD, int UIMM, int vB);
	bool gen_sse2_vspltw(int mnemo, int vD, int UIMM, int vB);
	uintptr gen_ssse3_vswap_mask(void);
	bool gen_ssse3_lvx(int mnemo, int vD, int rA, int rB);
	bool gen_ssse3_stvx(int mnemo, int vS, int rA, int rB);
	bool gen_ssse3_vperm(int mnemo, int vD, int vA, int vB, int vC);
#endif
};

#endif /* PPC_JIT_H */
