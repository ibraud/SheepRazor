/*
 *  ppc-execute.cpp - PowerPC semantics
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

#include <stdio.h>
#include <math.h>
#include <float.h>
#include <time.h>
#ifdef __MINGW64__
#include <fenv.h>
#endif
#include "cpu/vm.hpp"
#include <type_traits>
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-bitfields.hpp"
#include "cpu/ppc/ppc-operands.hpp"
#include "cpu/ppc/ppc-operations.hpp"
#include "cpu/ppc/ppc-execute.hpp"
#include "cpu/ppc/ppc-altivec-fp.hpp"
#include "cpu/ppc/ppc-altivec-sat.hpp"
#include "cpu/ppc/ppc-altivec-int.hpp"
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define PPC_MSUM_NEON 1
#else
#define PPC_MSUM_NEON 0
#endif
// SSE2 is part of the x86-64 baseline, so its intrinsics need no flags.
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(__aarch64__)
#include <emmintrin.h>
#define PPC_MSUM_SSE2 1
#else
#define PPC_MSUM_SSE2 0
#endif
#if PPC_A64_JIT
#include "cpu/jit/aarch64/ppc-jit.h"
#endif

// A store went to [EA, EA + SIZE): if the AArch64 JIT had compiled code
// there, drop it, as an icbi would (see ppc_jit_code_lines). SIZE is at most 128.
#if PPC_A64_JIT
#define NOTE_STORE(EA, SIZE) do {																\
	if (ppc_jit_a64_enabled && ppc_jit_aarch64_store_in_code_lines((EA), (SIZE))				\
		&& ppc_jit_aarch64_store_hits_code((EA), (SIZE)))										\
		invalidate_cache_range((EA), (uint32)(EA) + (SIZE));									\
} while (0)
#else
#define NOTE_STORE(EA, SIZE) do { } while (0)
#endif

#ifndef SHEEPSHAVER
#include "basic-kernel.hpp"
#endif

#ifdef SHEEPSHAVER
#include "main.h"
#include "prefs.h"
#include "strict_mode.h"
#endif

#if ENABLE_MON
#include "mon.h"
#include "mon_disass.h"
#endif

#define DEBUG 0
#include "debug.h"

/**
 *	Illegal & NOP instructions
 **/

void (*powerpc_cpu::illegal_observer)(powerpc_cpu *cpu, uint32 opcode) = NULL;

void powerpc_cpu::execute_illegal(uint32 opcode)
{
	if (illegal_observer)
		illegal_observer(this, opcode);
	else
		fprintf(stderr, "Illegal instruction at %08x, opcode = %08x\n", pc(), opcode);

#ifdef SHEEPSHAVER
	if (FaultIgnored(FAULT_ILLEGAL)) {
		increment_pc(4);
		return;
	}
#endif

#if ENABLE_MON
	disass_ppc(stdout, pc(), opcode);

	// Start up mon in real-mode
	const char *arg[4] = {"mon", "-m", "-r", NULL};
	mon(3, arg);
#endif
	abort();
}

void powerpc_cpu::execute_nop(uint32 opcode)
{
	increment_pc(4);
}

/**
 *  Floating-point rounding modes conversion
 **/

static inline int ppc_to_native_rounding_mode(int round)
{
	switch (round) {
	case 0: return FE_TONEAREST;
	case 1: return FE_TOWARDZERO;
	case 2: return FE_UPWARD;
	case 3: return FE_DOWNWARD;
	}
	return FE_TONEAREST;
}

/**
 *	Helper class to compute the overflow/carry condition
 *
 *		OP		Operation to perform
 */

template< class OP >
struct op_carry {
	static inline bool apply(uint32, uint32, uint32) {
		return false;
	}
};

template<>
struct op_carry<op_add> {
	static inline bool apply(uint32 a, uint32 b, uint32 c) {
		// TODO: use 32-bit arithmetic
		uint64 carry = (uint64)a + (uint64)b + (uint64)c;
		return (carry >> 32) != 0;
	}
};

template< class OP >
struct op_overflow {
	static inline bool apply(uint32, uint32, uint32) {
		return false;
	}
};

template<>
struct op_overflow<op_neg> {
	static inline bool apply(uint32 a, uint32, uint32) {
		return a == 0x80000000;
	};
};

template<>
struct op_overflow<op_add> {
	static inline bool apply(uint32 a, uint32 b, uint32 c) {
		// TODO: use 32-bit arithmetic
		int64 overflow = (int64)(int32)a + (int64)(int32)b + (int64)(int32)c;
		return (((uint64)overflow) >> 63) ^ (((uint32)overflow) >> 31);
	}
};

/**
 *	Perform an addition/subtraction
 *
 *		RA		Input operand register, possibly 0
 *		RB		Input operand either register or immediate
 *		RC		Input carry
 *		CA		Predicate to compute the carry out of the operation
 *		OE		Predicate to compute the overflow flag
 *		Rc		Predicate to record CR0
 **/

template< class RA, class RB, class RC, class CA, class OE, class Rc >
void powerpc_cpu::execute_addition(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 c = RC::get(this, opcode);
	uint32 d = a + b + c;

	// Set XER (CA) if instruction affects carry bit
	if (CA::test(opcode))
		xer().set_ca(op_carry<op_add>::apply(a, b, c));

	// Set XER (OV, SO) if instruction has OE set
	if (OE::test(opcode))
		xer().set_ov(op_overflow<op_add>::apply(a, b, c));

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Generic arithmetic instruction
 *
 *		OP		Operation to perform
 *		RD		Output register
 *		RA		Input operand register
 *		RB		Input operand register or immediate (optional: operand_NONE)
 *		RC		Input operand register or immediate (optional: operand_NONE)
 *		OE		Predicate to compute overflow flag
 *		Rc		Predicate to record CR0
 **/

template< class OP, class RD, class RA, class RB, class RC, class OE, class Rc >
void powerpc_cpu::execute_generic_arith(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 c = RC::get(this, opcode);

	uint32 d = op_apply<uint32, OP, RA, RB, RC>::apply(a, b, c);

	// Set XER (OV, SO) if instruction has OE set
	if (OE::test(opcode))
		xer().set_ov(op_overflow<OP>::apply(a, b, c));

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// commit result to output operand
	RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Rotate Left Word Immediate then Mask Insert
 *
 *		SH		Shift count
 *		MA		Mask value
 *		Rc		Predicate to record CR0
 **/

template< class SH, class MA, class Rc >
void powerpc_cpu::execute_rlwimi(uint32 opcode)
{
	const uint32 n = SH::get(this, opcode);
	const uint32 m = MA::get(this, opcode);
	const uint32 rs = operand_RS::get(this, opcode);
	const uint32 ra = operand_RA::get(this, opcode);
	uint32 d = op_ppc_rlwimi::apply(rs, n, m, ra);

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RA::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Shift instructions
 *
 *		OP		Operation to perform
 *		RD		Output operand
 *		RA		Source operand
 *		SH		Shift count
 *		SO		Shift operation
 *		CA		Predicate to compute carry bit
 *		Rc		Predicate to record CR0
 **/

template< class OP >
struct invalid_shift {
	static inline uint32 value(uint32) {
		return 0;
	}
};

template<>
struct invalid_shift<op_shra> {
	static inline uint32 value(uint32 r) {
		return 0 - (r >> 31);
	}
};

template< class OP, class RD, class RA, class SH, class SO, class CA, class Rc >
void powerpc_cpu::execute_shift(uint32 opcode)
{
	const uint32 n = SO::apply(SH::get(this, opcode));
	const uint32 r = RA::get(this, opcode);
	uint32 d;

	// Shift operation is valid only if rB[26] = 0
	if (n & 0x20) {
		d = invalid_shift<OP>::value(r);
		if (CA::test(opcode))
			xer().set_ca(d >> 31);
	}
	else {
		d = OP::apply(r, n);
		if (CA::test(opcode)) {
			const uint32 ca = (r & 0x80000000) && (r & ~(0xffffffff << n));
			xer().set_ca(ca);
		}
	}

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Branch conditional instructions
 *
 *		PC		Input program counter (PC, LR, CTR)
 *		BO		BO operand
 *		DP		Displacement operand
 *		AA		Predicate for absolute address
 *		LK		Predicate to record NPC into link register
 **/

template< class PC, class BO, class DP, class AA, class LK >
void powerpc_cpu::execute_branch(uint32 opcode)
{
	const int bo = BO::get(this, opcode);
	bool ctr_ok = true;
	bool cond_ok = true;

	if (BO_CONDITIONAL_BRANCH(bo)) {
		cond_ok = cr().test(BI_field::extract(opcode));
		if (!BO_BRANCH_IF_TRUE(bo))
			cond_ok = !cond_ok;
	}

	if (BO_DECREMENT_CTR(bo)) {
		ctr_ok = (ctr() -= 1) == 0;
		if (!BO_BRANCH_IF_CTR_ZERO(bo))
			ctr_ok = !ctr_ok;
	}

	const uint32 npc = pc() + 4;
	if (ctr_ok && cond_ok)
		pc() = ((AA::test(opcode) ? 0 : PC::get(this, opcode)) + DP::get(this, opcode)) & -4;
	else
		pc() = npc;

	if (LK::test(opcode))
		lr() = npc;
}

/**
 *	Compare instructions
 *
 *		RB		Second operand (GPR, SIMM, UIMM)
 *		CT		Type of variables to be compared (uint32, int32)
 **/

template< class RB, typename CT >
void powerpc_cpu::execute_compare(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 crfd = crfD_field::extract(opcode);
	record_cr(crfd, (CT)a < (CT)b ? -1 : ((CT)a > (CT)b ? +1 : 0));
	increment_pc(4);
}

/**
 *	Operations on condition register
 *
 *		OP		Operation to perform
 **/

template< class OP >
void powerpc_cpu::execute_cr_op(uint32 opcode)
{
	const uint32 crbA = crbA_field::extract(opcode);
	uint32 a = (cr().get() >> (31 - crbA)) & 1;
	const uint32 crbB = crbB_field::extract(opcode);
	uint32 b = (cr().get() >> (31 - crbB)) & 1;
	const uint32 crbD = crbD_field::extract(opcode);
	uint32 d = OP::apply(a, b) & 1;
	cr().set((cr().get() & ~(1 << (31 - crbD))) | (d << (31 - crbD)));
	increment_pc(4);
}

/**
 *	Divide instructions
 *
 *		SB		Signed division
 *		OE		Predicate to compute overflow
 *		Rc		Predicate to record CR0
 **/

template< bool SB, class OE, class Rc >
void powerpc_cpu::execute_divide(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = operand_RB::get(this, opcode);
	uint32 d;

	// Specialize divide semantic action
	if (OE::test(opcode))
		d = do_execute_divide<SB, true>(a, b);
	else
		d = do_execute_divide<SB, false>(a, b);

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Multiply instructions
 *
 *		HI		Predicate for multiply high word
 *		SB		Predicate for signed operation
 *		OE		Predicate to compute overflow
 *		Rc		Predicate to record CR0
 **/

template< bool HI, bool SB, class OE, class Rc >
void powerpc_cpu::execute_multiply(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = operand_RB::get(this, opcode);
	uint64 d = SB ? (int64)(int32)a * (int64)(int32)b : (uint64)a * (uint64)b;

	// Overflow if the product cannot be represented in 32 bits
	if (OE::test(opcode)) {
		xer().set_ov((d & UVAL64(0xffffffff80000000)) != 0 &&
					 (d & UVAL64(0xffffffff80000000)) != UVAL64(0xffffffff80000000));
	}

	// Only keep high word if multiply high instruction
	if (HI)
		d >>= 32;

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((uint32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, (uint32)d);

	increment_pc(4);
}

/**
 *  FPSCR status bits (see ppc-fpscr.hpp)
 *
 *		The host's overflow, underflow, zero divide and inexact flags
 *		stand for OX, UX, ZX and XX until fpscr_sync() reads them; the
 *		invalid flag stands for nothing, as the invalid operations are
 *		found before the operation.
 **/

#define FP_HOST_FLAGS (FE_OVERFLOW | FE_UNDERFLOW | FE_DIVBYZERO | FE_INEXACT)

bool powerpc_cpu::fp_host_flags_raised()
{
	return host_fetestexcept(FP_HOST_FLAGS) != 0;
}

void powerpc_cpu::fpscr_discard()
{
	fprf_sync();
	host_feclearexcept(FE_ALL_EXCEPT);
	fp_last.kind = PPC_FP_NONE;
}

// Host code that computes in floating point for itself, not for the guest,
// keeps the flags it raises out of the FPSCR this way. Flags raised before
// stay. The volatile accesses keep the computation between the two calls.
struct fp_host_flags_guard {
	int before;
	fp_host_flags_guard() : before(host_fetestexcept(FP_HOST_FLAGS)) { }
	// The flags raised since, which are then cleared
	int take() {
		febarrier();
		const int raised = host_fetestexcept(FP_HOST_FLAGS) & ~before;
		if (raised)
			host_feclearexcept(raised);
		return raised;
	}
};

// stfs and its kin: converting a double that is denormal in single raises
// the host's underflow and inexact flags, which are no FPSCR bits
// (section 8.2, stfs: no FPSCR bit changes)
static uint32 fp_store_single_quiet(uint64 v)
{
	const int exp = (v >> 52) & 0x7ff;
	if (exp < 874 || exp > 896)
		return fp_store_single_convert(v);
	fp_host_flags_guard g;
	volatile uint64 in = v;
	volatile uint32 out = fp_store_single_convert(in);
	const uint32 r = out;
	g.take();
	return r;
}

// The operation of KIND in double precision, in the current rounding mode
static double fp_kind_compute(uint32 kind, double a, double b, double c)
{
	volatile double va = a, vb = b, vc = c;
	switch (kind & ~PPC_FP_SINGLE) {
	case PPC_FP_ADD:	return va + vb;
	case PPC_FP_SUB:	return va - vb;
	case PPC_FP_MUL:	return va * vb;
	case PPC_FP_DIV:	return va / vb;
	case PPC_FP_MADD:	return mathlib_fmadd(va, vb, vc);
	case PPC_FP_MSUB:	return mathlib_fmsub(va, vb, vc);
	default:			return va;	// PPC_FP_FRSP rounds in fp_record_compute
	}
}

// The single-precision operation of KIND, rounded once. It is computed in
// double rounded toward zero, its last bit set if that was inexact
// ("rounding to odd"), then rounded to single in the current mode: a
// double holds a single's 24 bits and two more, so that the second
// rounding gives the result of one (S. Boldo and G. Melquiond, "Emulation
// of FMA and correctly rounded sums: proved algorithms using rounding to
// odd", IEEE Transactions on Computers 57(4), 2008). The flags raised are
// those of the operation in single, tininess included.
static double __attribute__((noinline)) fp_round_single_odd(uint32 kind, double a, double b, double c)
{
	const int had_inexact = host_fetestexcept(FE_INEXACT);
	const int round = host_fegetround();
	host_feclearexcept(FE_INEXACT);
	host_fesetround(FE_TOWARDZERO);
	volatile double t = fp_kind_compute(kind, a, b, c);
	febarrier();
	const bool inexact = host_fetestexcept(FE_INEXACT) != 0;
	host_fesetround(round);
	if (had_inexact)
		host_feraiseexcept(FE_INEXACT);
	union { double d; uint64 i; } u;
	u.d = t;
	if (inexact)
		u.i |= 1;
	volatile double odd = u.d;
	volatile float s = odd;
	// A result below the least normal single that rounds up to it is tiny
	// (section 3.3.6.2.2: tininess is detected before rounding); x86 hosts
	// detect it after rounding, and raise no underflow
	if (fabs((double)s) == FLT_MIN && fabs((double)odd) < FLT_MIN)
		host_feraiseexcept(FE_UNDERFLOW);
	return s;
}

// The same for a double-precision result rounded up to the least normal
// double: the operation again, rounded toward zero, raises the underflow
// flag exactly when it was tiny before rounding
static inline void fp_tiny_before_rounding(double d, uint32 kind, double a, double b, double c)
{
	if (fabs(d) == DBL_MIN) {
		const int round = host_fegetround();
		host_fesetround(FE_TOWARDZERO);
		volatile double t = fp_kind_compute(kind, a, b, c);
		(void)t;
		host_fesetround(round);
	}
}

// The single-precision instructions compute in double, then round to
// single. Rounding twice gives the result of rounding once except where
// the double result lies halfway between two singles (round to nearest
// then breaks a tie that was none), or is tiny in single (the first
// rounding can leave the second exact, and UX unset): those go through
// fp_round_single_odd. A double's low 29 bits are what a single drops.
static inline double fp_round_single(double v, uint32 kind, double a, double b, double c)
{
	union { double d; uint64 i; } u;
	u.d = v;
	const uint32 e = (u.i >> 52) & 0x7ff;
	if ((e <= 1023 - 126 && (u.i << 1) != 0) || ((u.i & 0x1fffffff) == 0x10000000 && e != 0x7ff))
		return fp_round_single_odd(kind, a, b, c);
	return (float)v;
}

// The last rounding operation again, for FI and FR
static double __attribute__((noinline)) fp_record_compute(uint32 kind, double a, double b, double c)
{
	if (kind & PPC_FP_SINGLE)
		return fp_round_single_odd(kind, a, b, c);
	volatile double vr = fp_kind_compute(kind, a, b, c);
	// Through memory, so that the compiler cannot convert to single
	// whatever the kind and then choose: the conversion raises flags
	if (kind == PPC_FP_FRSP) {
		volatile float vs = vr;
		vr = vs;
	}
	return vr;
}

// FI: the operation was inexact. FR: it rounded away from zero, which is
// how it can increment the fraction; the same operation rounded toward
// zero tells. An overflow with OE clear is inexact, as its default result
// (Table 3-15) differs from the exact one; FR is then left undefined by
// the architecture, and comes out as for any other rounding here.
static uint32 fp_rounding_bits(const ppc_fp_record & rec)
{
	// Conversion toward zero never increments the magnitude
	if (rec.kind == PPC_FP_FCTIWZ)
		return trunc(rec.a) != rec.a ? PPC_FPSCR_FI : 0;
	host_feclearexcept(FE_INEXACT);
	const double r = fp_record_compute(rec.kind, rec.a, rec.b, rec.c);
	febarrier();
	if (!host_fetestexcept(FE_INEXACT) || mathlib_isnan(r))
		return 0;
	const int round = host_fegetround();
	host_fesetround(FE_TOWARDZERO);
	const double t = fp_record_compute(rec.kind, rec.a, rec.b, rec.c);
	host_fesetround(round);
	return r != t ? PPC_FPSCR_FI | PPC_FPSCR_FR : PPC_FPSCR_FI;
}

// The exponent of X as frexp gives it (|X| is in [2^(e-1), 2^e)), and for a
// zero one far below any other, so that a zero never counts as the larger
static inline int fp_exponent_of(double x)
{
	int e;
	if (x == 0)
		return -5000;
	frexp(x, &e);
	return e;
}

static inline int fp_exponent_max(int x, int y)
{
	return x > y ? x : y;
}

// The biased exponent of X's bits
static inline int fp_biased_exponent(double x)
{
	union { double d; uint64 i; } u;
	u.d = x;
	return (u.i >> 52) & 0x7ff;
}

// Whether X is a single-precision number
static inline bool fp_is_single_number(double x)
{
	volatile float s = x;
	return (double)s == x;
}

// X rounded to a single's 24 bits in the current mode, with an unbounded
// exponent: rounded as a float between 0.5 and 1, where the conversion
// neither overflows, nor saturates toward zero, nor loses bits to a
// denormal, then scaled back
static double fp_round_24(double x)
{
	if (x == 0 || !mathlib_isfinite(x))
		return x;
	int e;
	const double m = frexp(x, &e);
	volatile float s = m;
	return ldexp((double)s, e);
}

// The double-precision operation of KIND on finite operands, its result
// multiplied by 2^K (K is -1536 or +1536) and rounded once in the current
// mode, or 0 where the result can be neither an overflow (K < 0) nor tiny
// (K > 0). The operands are scaled by their exponents (frexp), so that no
// step leaves a double's range and every step but the last is exact. An
// addend far below the rest of the result stands for anything of its sign
// below the result's last rounding place: the larger term is a multiple
// of 2^(e-106) (a product) or 2^(e-53), the result's rounding places are
// multiples of 2^(e-56) or coarser, and the addend's stand-in, 2^(e-120)
// or 2^(e-140), lies between the same two of them as the addend does. A
// zero addend has no stand-in: the exact result is then the product alone.
static double __attribute__((noinline)) fp_scaled_compute(uint32 kind, int k, double a, double b, double c)
{
	int ea, eb;
	volatile double ma = frexp(a, &ea), mb = frexp(b, &eb);
	volatile double r = 0;
	switch (kind & ~PPC_FP_SINGLE) {
	case PPC_FP_MUL:
		r = ldexp(ma * mb, ea + eb + k);
		break;
	case PPC_FP_DIV:
		r = ldexp(ma / mb, ea - eb + k);
		break;
	case PPC_FP_ADD:
	case PPC_FP_SUB: {
		// A sum overflows only from a term of 2^1023 or more, and is tiny
		// (and not zero) only from two terms below 2^-968
		const int e = fp_exponent_max(fp_exponent_of(a), fp_exponent_of(b));
		if (k < 0 ? e < 1000 : e > -900)
			return 0;
		volatile double x = a, y = b;
		x = a == 0 ? a : fp_exponent_of(a) < e - 130 ? copysign(ldexp(1.0, e + k - 120), a) : ldexp(a, k);
		y = b == 0 ? b : fp_exponent_of(b) < e - 130 ? copysign(ldexp(1.0, e + k - 120), b) : ldexp(b, k);
		r = (kind & ~PPC_FP_SINGLE) == PPC_FP_ADD ? x + y : x - y;
		break;
	}
	case PPC_FP_MADD:
	case PPC_FP_MSUB: {
		// a * b + c (or - c)
		const bool sub = (kind & ~PPC_FP_SINGLE) == PPC_FP_MSUB;
		const int p = (a == 0 || b == 0) ? -5000 : ea + eb, e = fp_exponent_of(c);
		if (k < 0 ? fp_exponent_max(p, e) < 1000 : fp_exponent_max(p, e) > -800)
			return 0;
		volatile double vc = c;
		if (p == -5000)
			r = sub ? -ldexp(vc, k) : ldexp(vc, k);
		else if (e < p - 140 && c != 0)
			r = sub ? mathlib_fmsub(ma, ldexp(mb, p + k), copysign(ldexp(1.0, p + k - 140), vc))
					: mathlib_fmadd(ma, ldexp(mb, p + k), copysign(ldexp(1.0, p + k - 140), vc));
		else if (p < e - 140) {
			volatile double s = (signbit(a) != 0) != (signbit(b) != 0) ? -ldexp(1.0, e + k - 140) : ldexp(1.0, e + k - 140);
			r = sub ? s - ldexp(vc, k) : s + ldexp(vc, k);
		}
		else
			r = sub ? mathlib_fmsub(ma, ldexp(mb, p + k), ldexp(vc, k)) : mathlib_fmadd(ma, ldexp(mb, p + k), ldexp(vc, k));
		break;
	}
	}
	return r;
}

// Enabled overflow and underflow (OE, UE): an operation whose result
// overflows with OE set, or is tiny with UE set, delivers it with its
// exponent adjusted, by 1536 for double precision and 192 for single
// precision and frsp (Table 3-14, p. 3-41; section 3.3.6.2.2 and Table
// 3-16, pp. 3-42 and 3-43; frsp, section D.4.1). Overflow is judged on the
// result rounded with an unbounded exponent; tininess before rounding, and
// with UE set an exact tiny result underflows too. XX, FI and FR say how
// the adjusted result was rounded (section 3.3.6.2.3). For the operation of
// KIND on finite operands A, B and C, as fp_kind_compute takes them, this
// gives the adjusted result in D (negated with NEGATE: fnmadd and its kin)
// and in BITS, OX or UX with XX, FI and FR, and returns true; it returns
// false where neither applies. Also false for a single-precision result
// still out of a single's range once adjusted, which the architecture
// leaves undefined, or one from operands that are not single-precision
// numbers: those keep the result as with the bit clear. frsp's result out
// of that range is defined: rounded to 24 bits, adjusted and delivered in
// double format (pp. D-9 to D-13). Host flags are left raised; the caller
// clears them.
static bool __attribute__((noinline)) fp_adjusted_result(uint32 kind, bool negate, uint32 fpscr, double a, double b, double c,
														  double *d, uint32 *bits)
{
	const uint32 op = kind & ~PPC_FP_SINGLE;
	const bool madd = op == PPC_FP_MADD || op == PPC_FP_MSUB;
	if (!(op >= PPC_FP_ADD && op <= PPC_FP_MSUB) && kind != PPC_FP_FRSP)
		return false;	// fsqrt and the conversions neither overflow nor are tiny here
	if (!mathlib_isfinite(a) || !mathlib_isfinite(b) || !mathlib_isfinite(c))
		return false;
	if ((kind & PPC_FP_SINGLE) && (!fp_is_single_number(a) || !fp_is_single_number(b) || (madd && !fp_is_single_number(c))))
		return false;
	const bool oe = (fpscr & PPC_FPSCR_OE) != 0, ue = (fpscr & PPC_FPSCR_UE) != 0;
	const int round = host_fegetround();
	if ((kind & PPC_FP_SINGLE) || kind == PPC_FP_FRSP) {
		// The result in double, rounded to odd (see fp_round_single_odd):
		// rounding it to single after the adjustment gives the result
		// rounded once
		double t = b;
		if (kind != PPC_FP_FRSP) {
			host_feclearexcept(FE_INEXACT);
			host_fesetround(FE_TOWARDZERO);
			volatile double vt = fp_kind_compute(kind, a, b, c);
			febarrier();
			const bool inexact = host_fetestexcept(FE_INEXACT) != 0;
			host_fesetround(round);
			union { double d; uint64 i; } u;
			u.d = vt;
			if (inexact)
				u.i |= 1;
			t = u.d;
		}
		const bool tiny = fabs(t) < FLT_MIN && t != 0;
		// Exact where they are used: an overflow's T scaled down is 2^-64
		// or more, a tiny T (perhaps a double's denormal) scaled up is
		// 2^-882 or more
		const double over = ldexp(t, -192), under = ldexp(t, 192);
		uint32 x = 0;
		double ts = 0;
		if (oe && fp_biased_exponent(fp_round_24(over)) >= 1023 - 64) {	// 2^-64 up
			x = PPC_FPSCR_OX;
			ts = over;
		} else if (ue && tiny) {
			x = PPC_FPSCR_UX;
			ts = under;
		} else
			return false;
		const double r = fp_round_24(ts);
		// Still out of a single's range: frsp delivers it in double format
		// (section D.4.1); for the single-precision arithmetic it is
		// undefined
		if (kind != PPC_FP_FRSP && !(fabs(r) >= FLT_MIN && fabs(r) <= FLT_MAX))
			return false;
		if (r != ts)
			x |= PPC_FPSCR_XX | PPC_FPSCR_FI | (fabs(r) > fabs(ts) ? PPC_FPSCR_FR : 0);
		*d = negate ? -r : r;
		*bits = x;
		return true;
	}
	for (int pass = 0; pass < 2; pass++) {
		if (pass == 0 ? !oe : !ue)
			continue;
		const int k = pass == 0 ? -1536 : 1536;
		host_feclearexcept(FE_INEXACT);
		const double r = fp_scaled_compute(kind, k, a, b, c);
		febarrier();
		const bool inexact = host_fetestexcept(FE_INEXACT) != 0;
		host_fesetround(FE_TOWARDZERO);
		const double t = fp_scaled_compute(kind, k, a, b, c);
		host_fesetround(round);
		// 2^-512 up for an overflow; below 2^514 for a tiny result
		if (pass == 0 ? fp_biased_exponent(r) >= 1023 - 512 : (t != 0 && fp_biased_exponent(t) < 1023 + 514)) {
			*d = negate ? -r : r;
			*bits = (pass == 0 ? PPC_FPSCR_OX : PPC_FPSCR_UX) |
				(inexact ? PPC_FPSCR_XX | PPC_FPSCR_FI | (r != t ? PPC_FPSCR_FR : 0) : 0);
			return true;
		}
	}
	return false;
}

// Sets the FPSCR for an adjusted result, as for any result (FPRF its class
// and sign: a normal number), and CR1 with RC; false with neither an
// enabled overflow nor an enabled underflow, the FPSCR as it was
bool powerpc_cpu::fp_deliver_adjusted(uint32 kind, bool negate, bool rc, double a, double b, double c, double *d)
{
	fpscr_sync();
	uint32 bits = 0;
	const bool adjusted = fp_adjusted_result(kind, negate, fpscr(), a, b, c, d, &bits);
	host_feclearexcept(FE_ALL_EXCEPT);
	if (!adjusted)
		return false;
	const uint32 rounding = PPC_FPSCR_FI | PPC_FPSCR_FR;
	const uint32 fprf = signbit(*d) ? FPSCR_FPRF_FL_field::mask() : FPSCR_FPRF_FG_field::mask();
	fpscr() = ppc_fpscr_raise((fpscr() & ~(rounding | FPSCR_FPRF_field::mask())) | (bits & rounding) | fprf, bits & ~rounding);
	if (rc)
		record_cr1();
	return true;
}

void powerpc_cpu::fprf_sync_slow()
{
	fp_last.kind &= ~PPC_FP_FPRF;
	fpscr() = (fpscr() & ~FPSCR_FPRF_field::mask()) | ppc_fprf_of_bits(fp_fprf_bits);
}

void powerpc_cpu::fpscr_sync_slow()
{
	fprf_sync();
	febarrier();
	const int raised = host_fetestexcept(FP_HOST_FLAGS);
	uint32 f = fpscr();
	if (fp_last.kind != PPC_FP_NONE) {
		const ppc_fp_record rec = fp_last;
		fp_last.kind = PPC_FP_NONE;
		f &= ~(PPC_FPSCR_FI | PPC_FPSCR_FR);
		if (rec.kind != PPC_FP_CLEAR)
			f |= fp_rounding_bits(rec);
	}
	uint32 x = 0;
	if (raised & FE_OVERFLOW)
		x |= PPC_FPSCR_OX;
	if (raised & FE_UNDERFLOW)
		x |= PPC_FPSCR_UX;
	if (raised & FE_DIVBYZERO)
		x |= PPC_FPSCR_ZX;
	if (raised & FE_INEXACT)
		x |= PPC_FPSCR_XX;
	host_feclearexcept(FE_ALL_EXCEPT);
	fpscr() = ppc_fpscr_raise(f, x);
}

/**
 *	Floating-point arithmetic
 *
 *		FP		Floating Point type
 *		OP		Operation to perform
 *		RD		Output register
 *		RA		Input operand
 *		RB		Input operand (optional)
 *		RC		Input operand (optional)
 *		Rc		Predicate to record CR1
 *		FPSCR	Predicate to compute FPSCR bits
 **/

// The single-precision multiply-adds with negation round inside the
// operation, and so have FP double: their invalid operations are those of
// the double forms
template<> struct fp_exception_condition<op_fnmadds> : fp_fma_exception_condition<double, false> { };
template<> struct fp_exception_condition<op_fnmsubs> : fp_fma_exception_condition<double, true> { };

// fres and frsqrte (section 8.2, their tables): a zero operand divides by
// zero, a signalling NaN is invalid, and so is a negative operand of
// frsqrte, -infinity included
template<> struct fp_exception_condition<op_fres> {
	static inline uint32 apply(double b) {
		if (b == 0)
			return PPC_FPSCR_ZX;
		return is_SNaN(b) ? PPC_FPSCR_VXSNAN : 0;
	}
};
template<> struct fp_exception_condition<op_frsqrte> {
	static inline uint32 apply(double b) {
		if (b == 0)
			return PPC_FPSCR_ZX;
		if (is_SNaN(b))
			return PPC_FPSCR_VXSNAN;
		return !is_NaN(b) && signbit(b) ? PPC_FPSCR_VXSQRT : 0;
	}
};

// What fpscr_sync() computes again for FI and FR
template< class OP > struct fp_record_kind { static const uint32 value = PPC_FP_CLEAR; };
template<> struct fp_record_kind<op_fadd> { static const uint32 value = PPC_FP_ADD; };
template<> struct fp_record_kind<op_fsub> { static const uint32 value = PPC_FP_SUB; };
template<> struct fp_record_kind<op_fmul> { static const uint32 value = PPC_FP_MUL; };
template<> struct fp_record_kind<op_fdiv> { static const uint32 value = PPC_FP_DIV; };
template<> struct fp_record_kind<op_fmadd> { static const uint32 value = PPC_FP_MADD; };
template<> struct fp_record_kind<op_fmsub> { static const uint32 value = PPC_FP_MSUB; };
template<> struct fp_record_kind<op_fnmadd> { static const uint32 value = PPC_FP_MADD; };
template<> struct fp_record_kind<op_fnmsub> { static const uint32 value = PPC_FP_MSUB; };
template<> struct fp_record_kind<op_fnmadds> { static const uint32 value = PPC_FP_MADD | PPC_FP_SINGLE; };
template<> struct fp_record_kind<op_fnmsubs> { static const uint32 value = PPC_FP_MSUB | PPC_FP_SINGLE; };

// fnmadds and fnmsubs negate their result after rounding it to single
template< class OP > struct fp_negates_single { static const bool value = false; };
template<> struct fp_negates_single<op_fnmadds> { static const bool value = true; };
template<> struct fp_negates_single<op_fnmsubs> { static const bool value = true; };

// The instructions that negate the rounded result of the operation their
// record names (fp_adjusted_result)
template< class OP > struct fp_negates { static const bool value = fp_negates_single<OP>::value; };
template<> struct fp_negates<op_fnmadd> { static const bool value = true; };
template<> struct fp_negates<op_fnmsub> { static const bool value = true; };

// The estimates: their result stays as it was computed, and their own
// flags are worked out apart from it. 1 for fres, 2 for frsqrte.
template< class OP > struct fp_is_estimate { static const int value = 0; };
template<> struct fp_is_estimate<op_fres> { static const int value = 1; };
template<> struct fp_is_estimate<op_frsqrte> { static const int value = 2; };

// The estimates themselves (section 8.2, fres and frsqrte). As before, frB
// is rounded to single first while it is a single-precision number; out of
// that range the rounding would change its class (above FLT_MAX it becomes
// an infinity, a double denormal zero), so the estimate is worked out from
// frB itself: rounded to single for fres, double for frsqrte, whose result
// is a double-precision estimate. A NaN operand gives itself, made quiet,
// and for fres, a single-precision instruction, with the low-order 29
// fraction bits cleared (section 3.3.4); an invalid frsqrte gives the
// default quiet NaN.
template< class OP, int E = fp_is_estimate<OP>::value >
struct fp_estimate {
	static inline double apply(double b, uint32 x)
	{
		if (fp_is_nan(b) || (x & PPC_FPSCR_VXSQRT)) {
			union { double d; uint64 i; } n;
			n.d = fp_nan_result(b, b, b);
			if (E == 1)
				n.i &= ~UVAL64(0x1fffffff);
			return n.d;
		}
		volatile double vb = b;
		const double m = fabs(b);
		if (m == 0 || m == HUGE_VAL || (m >= FLT_MIN && m <= FLT_MAX)) {
			volatile float r = OP::apply(vb);
			return r;
		}
		if (E == 1) {
			volatile float r = (float)(1.0 / vb);
			return r;
		}
		volatile double r = 1.0 / sqrt(vb);
		return r;
	}
};
template< class OP >
struct fp_estimate<OP, 0> {
	static inline double apply(double, uint32) { return 0; }
};

// The invalid operations of the add, subtract, multiply and multiply-add
// instructions all need a NaN or an infinite operand; fdiv's need one or a
// zero divisor, as does its zero divide. Their full checks are skipped
// without one. 0: always checked; 1: a NaN or an infinity; 2: or a zero
// divisor.
template< class OP > struct fp_check_filter { static const int value = 0; };
template<> struct fp_check_filter<op_fadd> { static const int value = 1; };
template<> struct fp_check_filter<op_fsub> { static const int value = 1; };
template<> struct fp_check_filter<op_fmul> { static const int value = 1; };
template<> struct fp_check_filter<op_fmadd> { static const int value = 1; };
template<> struct fp_check_filter<op_fmsub> { static const int value = 1; };
template<> struct fp_check_filter<op_fnmadd> { static const int value = 1; };
template<> struct fp_check_filter<op_fnmsub> { static const int value = 1; };
template<> struct fp_check_filter<op_fnmadds> { static const int value = 1; };
template<> struct fp_check_filter<op_fnmsubs> { static const int value = 1; };
template<> struct fp_check_filter<op_fdiv> { static const int value = 2; };

// The operands that are not used are zero here (null_operand)
template< class OP >
static inline bool fp_may_except(double a, double b, double c)
{
	if (fp_check_filter<OP>::value == 0)
		return true;
	union { double d; uint64 i; } ua, ub, uc;
	ua.d = a; ub.d = b; uc.d = c;
	const uint64 exp = UVAL64(0x7ff0000000000000);
	const bool special = ((ua.i & exp) == exp) | ((ub.i & exp) == exp) | ((uc.i & exp) == exp);
	return special || (fp_check_filter<OP>::value == 2 && (ub.i << 1) == 0);
}

// Where FPSCR[OE] or [UE] sends an instruction to fp_deliver_adjusted, the
// usual computation is made from what this empty statement gives back: a
// statement with side effects stays below the branch that leads to it, and
// so does every operation that needs its result. Clang does not keep to
// -ftrapping-math, and without it may compute the operation above the test
// to join it with the tests around it: with this test and the test of the
// operands made one branch, it did so in 11 of execute_fp_arith's 16
// instances that test. The computation's host flags would then stand in the
// FPSCR for the adjusted result's. GCC, under -ftrapping-math (its default),
// does not move a floating-point operation that may trap above a branch; the
// statement is there too, so that the order does not rest on a flag. It
// costs clang a register move in the usual path, where the operand is also
// kept for the record of the operation. On 32-bit x86 the operand is on the
// x87 stack, where no constraint holds it without moves, and the order rests
// on -ftrapping-math. One operand that the operation reads is enough: A for
// the arithmetic, which every operation that comes here reads, B for frsp.
static inline double fp_after_test(double a)
{
#if defined(__GNUC__) && defined(__aarch64__)
	__asm__ volatile("" : "+w" (a));
#elif defined(__GNUC__) && defined(__x86_64__)
	__asm__ volatile("" : "+x" (a));
#endif
	return a;
}

// The bits of FP operand R, never through a host double (see
// is_SNaN_bits); operand_fp_NONE gives 0
template< class R > struct fp_operand_bits {
	static inline uint64 get(powerpc_cpu *, uint32) { return 0; }
};
template< class field > struct fp_operand_bits< fpr_operand<field> > {
	static inline uint64 get(powerpc_cpu * cpu, uint32 opcode) { return cpu->fpr_dw(field::extract(opcode)); }
	static inline void set(powerpc_cpu * cpu, uint32 opcode, uint64 v) { cpu->fpr_dw(field::extract(opcode)) = v; }
};

// fmr, fabs, fneg, fnabs and fsel on the registers' bits: they copy a
// register, changing at most its sign, and touch no FPSCR bit (section
// 4.2.2.6, p. 4-28; fsel, p. 4-23), so a signalling NaN stays one
template< class OP > struct fp_bits_op {
	static const bool value = false;
	static inline uint64 apply(uint64, uint64, uint64) { return 0; }
};
#define DEFINE_FP_BITS_OP(OP, EXPR) \
template<> struct fp_bits_op<op_##OP> { \
	static const bool value = true; \
	static inline uint64 apply(uint64 x, uint64 y, uint64 z) { return EXPR; } \
}
// fsel's frA >= 0: a zero of either sign, or a positive number; not a NaN
static inline bool fp_bits_ge_zero(uint64 x)
{
	if ((x & UVAL64(0x7fffffffffffffff)) > UVAL64(0x7ff0000000000000))
		return false;
	return (x >> 63) == 0 || (x << 1) == 0;
}
DEFINE_FP_BITS_OP(fnop, x);
DEFINE_FP_BITS_OP(fabs, x & UVAL64(0x7fffffffffffffff));
DEFINE_FP_BITS_OP(fnabs, x | UVAL64(0x8000000000000000));
DEFINE_FP_BITS_OP(fneg, x ^ UVAL64(0x8000000000000000));
DEFINE_FP_BITS_OP(fsel, fp_bits_ge_zero(x) ? y : z);
#undef DEFINE_FP_BITS_OP

// Whether the exceptions X keep frD and FPRF unchanged: an invalid
// operation with VE set, a zero divide with ZE set (section 3.3.6.1)
static inline bool fp_exception_suppresses(uint32 x, uint32 fpscr)
{
	return ((x & PPC_FPSCR_VX_ALL) && FPSCR_VE_field::test(fpscr)) ||
		   ((x & PPC_FPSCR_ZX) && FPSCR_ZE_field::test(fpscr));
}

// The operation as the host computes it, NaNs left as they come: for the
// usual case below, which takes no NaN result
template< class OP >
struct op_fp_raw {
	static inline double apply(double x, double y) { return OP::raw(x, y); }
	static inline double apply(double x, double y, double z) { return OP::raw(x, y, z); }
};
template< class OP, class RA, class RB, class RC, bool RAW = (fp_check_filter<OP>::value != 0) >
struct fp_usual_compute {
	static inline double apply(double a, double b, double c) { return op_apply<double, op_fp_raw<OP>, RA, RB, RC>::apply(a, b, c); }
};
template< class OP, class RA, class RB, class RC >
struct fp_usual_compute<OP, RA, RB, RC, false> {
	static inline double apply(double a, double b, double c) { return op_apply<double, OP, RA, RB, RC>::apply(a, b, c); }
};

// Whether a + b, a - b (ADD, SUB) or a * b (MUL) is exact in double because
// of what the operands are: two normal numbers of 24 significant bits, as
// the single-precision instructions leave them. Their product has 48 bits
// at most; their sum or difference fits in 53 while the exponents differ
// by 28 or less (the larger one's top bit, a carry, and down to the
// smaller one's last bit: the difference plus 25 bits).
static inline bool fp_single_operands_exact(uint32 kind, double a, double b)
{
	union { double d; uint64 i; } ua, ub;
	ua.d = a; ub.d = b;
	if (((ua.i | ub.i) & 0x1fffffff) != 0)
		return false;
	const int ea = (ua.i >> 52) & 0x7ff, eb = (ub.i >> 52) & 0x7ff;
	if (ea == 0 || eb == 0)
		return false;
	switch (kind & ~PPC_FP_SINGLE) {
	case PPC_FP_MUL:
		return true;
	case PPC_FP_ADD:
	case PPC_FP_SUB:
		return ea - eb <= 28 && eb - ea <= 28;
	}
	return false;
}

template< class FP, class OP, class RD, class RA, class RB, class RC, class Rc, bool FPSCR, bool FAST >
void powerpc_cpu::execute_fp_arith(uint32 opcode)
{
	if (!FPSCR && fp_bits_op<OP>::value) {
		// fmr, fneg, fabs, fnabs and fsel change no FPSCR bit
		const uint64 d = fp_bits_op<OP>::apply(fp_operand_bits<RA>::get(this, opcode),
											   fp_operand_bits<RB>::get(this, opcode),
											   fp_operand_bits<RC>::get(this, opcode));
		if (Rc::test(opcode))
			record_cr1();
		fp_operand_bits<RD>::set(this, opcode, d);
		increment_pc(4);
		return;
	}

	const double a = RA::get(this, opcode);
	const double b = RB::get(this, opcode);
	const double c = RC::get(this, opcode);

	if (!FPSCR) {
		// fmr, fneg, fabs, fnabs and fsel change no FPSCR bit
		FP d = op_apply<double, OP, RA, RB, RC>::apply(a, b, c);
		if (Rc::test(opcode))
			record_cr1();
		RD::set(this, opcode, d);
		increment_pc(4);
		return;
	}

	// The usual case, kept short: no invalid operation or zero divide can
	// occur, and the result is a normal number that one rounding gives,
	// from 2^-1021 up (the least normal can be a tiny result rounded up:
	// see fp_tiny_before_rounding). For the single-precision instructions,
	// a double result between 2^-125 and 2^127 that is not halfway between
	// two singles (see fp_round_single), or one that is and is the exact
	// result: the sum, difference or product of two single-precision
	// numbers is often such a tie (one in four sums of numbers of like
	// size), and rounding it to single is then the one rounding. Anything
	// else goes through execute_fp_arith_full, which computes the
	// operation again. With OE or UE set, every instruction goes there
	// before anything is computed: an overflow or a tiny result is then
	// delivered adjusted, and the flags of a computation here would stand
	// in the FPSCR for the adjusted one's (see fp_deliver_adjusted), which
	// fp_after_test makes sure of. The expectation keeps this case the one
	// that falls through. FAST is the same handler for a block decoded
	// while OE and UE were clear, which leaves the test out (see
	// fp_enables_set in ppc-cpu.cpp).
#if PPC_FP_ENABLES_ASSERT
	if (FAST) {
		if (fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE))
			fp_fast_handler_failed(opcode);
		fp_fast_count++;
	}
#endif
	if (!fp_is_estimate<OP>::value &&
		__builtin_expect((FAST || !(fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE))) && !fp_may_except<OP>(a, b, c), 1)) {
		const uint32 kind = fp_record_kind<OP>::value | (sizeof(FP) == 4 ? PPC_FP_SINGLE : 0);
		const double v = fp_usual_compute<OP, RA, RB, RC>::apply(FAST ? a : fp_after_test(a), b, c);
		union { double d; uint64 i; } u;
		u.d = v;
		const uint64 m = u.i << 1;
		const bool usual = (kind & PPC_FP_SINGLE) ?
			m - (UVAL64(1023 - 125) << 53) < (UVAL64(127 + 125) << 53) &&
				((u.i & 0x1fffffff) != 0x10000000 || fp_single_operands_exact(kind, a, b)) :
			m - (UVAL64(2) << 53) < (UVAL64(0x7fd) << 53);
		if (usual) {
			FP d;
			if (kind & PPC_FP_SINGLE)
				d = fp_negates_single<OP>::value ? -(double)(float)v : (float)v;
			else
				d = v;
			fp_note(kind, a, b, c);
			const bool negative = (u.i >> 63) ^ fp_negates_single<OP>::value;
			fpscr() = (fpscr() & ~FPSCR_FPRF_field::mask()) |
				(negative ? FPSCR_FPRF_FL_field::mask() : FPSCR_FPRF_FG_field::mask());
			if (Rc::test(opcode))
				record_cr1();
			RD::set(this, opcode, d);
			increment_pc(4);
			return;
		}
	}
	execute_fp_arith_full<FP, OP, RD, RA, RB, RC, Rc>(opcode, a, b, c);
}

template< class FP, class OP, class RD, class RA, class RB, class RC, class Rc >
void __attribute__((noinline)) powerpc_cpu::execute_fp_arith_full(uint32 opcode, double a, double b, double c)
{
	// With an exception that keeps frD, FPRF stays as the last result left it
	fprf_sync();

	// Invalid operations and zero divides are found before the operation
	uint32 x = fp_may_except<OP>(a, b, c) ? op_apply<uint32, fp_exception_condition<OP>, RA, RB, RC>::apply(a, b, c) : 0;
	// Each of these instructions finds a signalling NaN operand invalid
	if (is_SNaN_bits(fp_operand_bits<RA>::get(this, opcode)) || is_SNaN_bits(fp_operand_bits<RB>::get(this, opcode)) ||
		is_SNaN_bits(fp_operand_bits<RC>::get(this, opcode)))
		x |= PPC_FPSCR_VXSNAN;
	const bool suppressed = x && fp_exception_suppresses(x, fpscr());
	// The record of the operation; with PPC_FP_SINGLE, rounded to single
	const uint32 kind = fp_record_kind<OP>::value | (sizeof(FP) == 4 ? PPC_FP_SINGLE : 0);

	// An enabled overflow or underflow delivers the result with its
	// exponent adjusted. With OE or UE set, every engine comes here
	// before it computes anything.
	double adjusted;
	if (!fp_is_estimate<OP>::value && !x && (fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE)) &&
		fp_deliver_adjusted(kind, fp_negates<OP>::value, Rc::test(opcode), a, b, c, &adjusted)) {
		RD::set(this, opcode, adjusted);
		increment_pc(4);
		return;
	}

	FP d = 0;
	if (fp_is_estimate<OP>::value) {
		// The estimate's own computation raises flags of its own
		fp_host_flags_guard g;
		if (!suppressed)
			d = fp_estimate<OP>::apply(a, x);
		g.take();
		// fres: overflow and underflow as for the exact reciprocal,
		// rounded to single; no inexact (section 8.2, fres)
		if (fp_is_estimate<OP>::value == 1 && !x) {
			fp_host_flags_guard p;
			volatile double q = 1.0 / a;
			volatile float qs = (float)q;
			(void)qs;
			const int raised = p.take();
			if (raised & FE_OVERFLOW)
				x |= PPC_FPSCR_OX;
			// Tiny before rounding, as in fp_round_single_odd
			if ((raised & FE_UNDERFLOW) || (fabs((double)qs) == FLT_MIN && fabs((double)q) < FLT_MIN))
				x |= PPC_FPSCR_UX;
		}
	}
	else if (!suppressed) {
		const double v = op_apply<double, OP, RA, RB, RC>::apply(fp_after_test(a), b, c);
		if (kind & PPC_FP_SINGLE) {
			const double s = fp_round_single(v, kind, a, b, c);
			d = fp_negates_single<OP>::value && !fp_is_nan(s) ? fp_negate_rounded(s) : s;
		}
		else {
			d = v;
			fp_tiny_before_rounding(v, kind, a, b, c);
		}
	}

	if (x) {
		fpscr_raise(x);
		// FR and FI are cleared, as the estimates' are here
		fp_last.kind = PPC_FP_CLEAR;
	}
	else if (fp_is_estimate<OP>::value)
		fp_last.kind = PPC_FP_CLEAR;
	else
		fp_note(kind, a, b, c);

	if (!suppressed) {
		// FPSCR[FPRF] is set to the class and sign of the result; for
		// the single-precision instructions, of the single-precision
		// result (section 3.3.4, page 3-23). fnmadds
		// and fnmsubs compute in double, to negate after rounding, and
		// fres keeps its single result in a double.
		if (sizeof(FP) == 8 && ((fp_record_kind<OP>::value & PPC_FP_SINGLE) || fp_is_estimate<OP>::value == 1))
			fp_classify((float)d);
		else
			fp_classify(d);
	}

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	// Commit result to output operand
	if (!suppressed)
		RD::set(this, opcode, d);
	increment_pc(4);
}

/**
 *	Load/store instructions
 *
 *		OP		Operation to perform on loaded value
 *		RA		Base operand
 *		RB		Displacement (GPR(RB), EXTS(d))
 *		LD		Load operation?
 *		SZ		Size of load/store operation
 *		UP		Update RA with EA
 *		RX		Reverse operand
 **/

template< int SZ, bool RX >
struct memory_helper;

#define DEFINE_MEMORY_HELPER(SIZE)																\
template< bool RX >																				\
struct memory_helper<SIZE, RX>																	\
{																								\
	static inline uint32 load(uint32 ea) {														\
		return RX ? vm_read_memory_##SIZE##_reversed(ea) : vm_read_memory_##SIZE(ea);			\
	}																							\
	static inline void store(uint32 ea, uint32 value) {											\
		RX ? vm_write_memory_##SIZE##_reversed(ea, value) : vm_write_memory_##SIZE(ea, value);	\
	}																							\
}

DEFINE_MEMORY_HELPER(1);
DEFINE_MEMORY_HELPER(2);
DEFINE_MEMORY_HELPER(4);

template< class OP, class RA, class RB, bool LD, int SZ, bool UP, bool RX >
void powerpc_cpu::execute_loadstore(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 ea = a + b;

	if (LD)
		operand_RD::set(this, opcode, OP::apply(memory_helper<SZ, RX>::load(ea)));
	else {
		memory_helper<SZ, RX>::store(ea, operand_RS::get(this, opcode));
		NOTE_STORE(ea, SZ);
	}

	if (UP)
		RA::set(this, opcode, ea);

	increment_pc(4);
}

template< class RA, class DP, bool LD >
void powerpc_cpu::execute_loadstore_multiple(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 d = DP::get(this, opcode);
	uint32 ea = a + d;
/*
	// FIXME: generate exception if ea is not word-aligned
	if ((ea & 3) != 0) {
#ifdef SHEEPSHAVER
		D(bug("unaligned load/store multiple to %08x\n", ea));
		increment_pc(4);
		return;
#else
		abort();
#endif
	}
*/
	int r = LD ? rD_field::extract(opcode) : rS_field::extract(opcode);
	while (r <= 31) {
		if (LD)
			gpr(r) = vm_read_memory_4(ea);
		else {
			vm_write_memory_4(ea, gpr(r));
			NOTE_STORE(ea, 4);
		}
		r++;
		ea += 4;
	}

	increment_pc(4);
}

/**
 *	Floating-point load/store instructions
 *
 *		RA		Base operand
 *		RB		Displacement (GPR(RB), EXTS(d))
 *		LD		Load operation?
 *		DB		Predicate for double value
 *		UP		Predicate to update RA with EA
 **/

template< class RA, class RB, bool LD, bool DB, bool UP >
void powerpc_cpu::execute_fp_loadstore(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 ea = a + b;
	uint64 v;

	if (LD) {
		if (DB)
			v = vm_read_memory_8(ea);
		else
			v = fp_load_single_convert(vm_read_memory_4(ea));
		operand_fp_dw_RD::set(this, opcode, v);
	}
	else {
		v = operand_fp_dw_RS::get(this, opcode);
		if (DB)
			vm_write_memory_8(ea, v);
		else
			vm_write_memory_4(ea, fp_store_single_quiet(v));
		NOTE_STORE(ea, DB ? 8 : 4);
	}

	if (UP)
		RA::set(this, opcode, ea);

	increment_pc(4);
}

void powerpc_cpu::execute_stfiwx(uint32 opcode)
{
	const uint32 ea = operand_RA_or_0::get(this, opcode) + operand_RB::get(this, opcode);
	vm_write_memory_4(ea, (uint32)operand_fp_dw_RS::get(this, opcode));
	NOTE_STORE(ea, 4);
	increment_pc(4);
}

/**
 *	Load/Store String Word instruction
 *
 *		RA		Input operand as base EA
 *		IM		lswi mode?
 *		NB		Number of bytes to transfer
 **/

template< class RA, bool IM, class NB >
void powerpc_cpu::execute_load_string(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode);
	if (!IM)
		ea += operand_RB::get(this, opcode);

	int nb = NB::get(this, opcode);
	if (IM && nb == 0)
		nb = 32;

	int rd = rD_field::extract(opcode);
#if 1
	int i;
	for (i = 0; nb - i >= 4; i += 4, rd = (rd + 1) & 0x1f)
		gpr(rd) = vm_read_memory_4(ea + i);
	switch (nb - i) {
	case 1:
		gpr(rd) = vm_read_memory_1(ea + i) << 24;
		break;
	case 2:
		gpr(rd) = vm_read_memory_2(ea + i) << 16;
		break;
	case 3:
		gpr(rd) = (vm_read_memory_2(ea + i) << 16) + (vm_read_memory_1(ea + i + 2) << 8);
		break;
	}
#else
	for (int i = 0; i < nb; i++) {
		switch (i & 3) {
		case 0:
			gpr(rd) = vm_read_memory_1(ea + i) << 24;
			break;
		case 1:
			gpr(rd) = (gpr(rd) & 0xff00ffff) | (vm_read_memory_1(ea + i) << 16);
			break;
		case 2:
			gpr(rd) = (gpr(rd) & 0xffff00ff) | (vm_read_memory_1(ea + i) << 8);
			break;
		case 3:
			gpr(rd) = (gpr(rd) & 0xffffff00) | vm_read_memory_1(ea + i);
			rd = (rd + 1) & 0x1f;
			break;
		}
	}
#endif

	increment_pc(4);
}

template< class RA, bool IM, class NB >
void powerpc_cpu::execute_store_string(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode);
	if (!IM)
		ea += operand_RB::get(this, opcode);

	int nb = NB::get(this, opcode);
	if (IM && nb == 0)
		nb = 32;

	int rs = rS_field::extract(opcode);
	int sh = 24;
	for (int i = 0; i < nb; i++) {
		vm_write_memory_1(ea + i, gpr(rs) >> sh);
		sh -= 8;
		if (sh < 0) {
			sh = 24;
			rs = (rs + 1) & 0x1f;
		}
	}
	if (nb > 0)
		NOTE_STORE(ea, (uint32)nb);

	increment_pc(4);
}

/**
 *	Load Word and Reserve Indexed / Store Word Conditional Indexed
 *
 *		RA		Input operand as base EA
 **/

template< class RA >
void powerpc_cpu::execute_lwarx(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + operand_RB::get(this, opcode);
	uint32 reserve_data = vm_read_memory_4(ea);
	regs().reserve_valid = 1;
	regs().reserve_addr = ea;
#if KPX_MAX_CPUS != 1
	regs().reserve_data = reserve_data;
#endif
	operand_RD::set(this, opcode, reserve_data);
	increment_pc(4);
}

template< class RA >
void powerpc_cpu::execute_stwcx(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + operand_RB::get(this, opcode);
	cr().clear(0);
	if (regs().reserve_valid) {
		if (regs().reserve_addr == ea /* physical_addr(EA) */
#if KPX_MAX_CPUS != 1
			/* HACK: if another processor wrote to the reserved block,
			   nothing happens, i.e. we should operate as if reserve == 0 */
			&& regs().reserve_data == vm_read_memory_4(ea)
#endif
			) {
			vm_write_memory_4(ea, operand_RS::get(this, opcode));
			NOTE_STORE(ea, 4);
			cr().set(0, standalone_CR_EQ_field::mask());
		}
		regs().reserve_valid = 0;
	}
	cr().set_so(0, xer().get_so());
	increment_pc(4);
}

/**
 *	Floating-point compare instruction
 *
 *		OC		Predicate for ordered compare
 **/

template< bool OC >
void powerpc_cpu::execute_fp_compare(uint32 opcode)
{
	const double a = operand_fp_RA::get(this, opcode);
	const double b = operand_fp_RB::get(this, opcode);
	const int crfd = crfD_field::extract(opcode);
	int c;

	if (is_NaN(a) || is_NaN(b))
		c = 1;
	else if (isless(a, b))
		c = 8;
	else if (isgreater(a, b))
		c = 4;
	else
		c = 2;

	// FPCC is four of FPRF's five bits; C stays as the last result left it
	fprf_sync();
	FPSCR_FPCC_field::insert(fpscr(), c);
	cr().set(crfd, c);

	// Invalid operations (section 8.2, fcmpo and fcmpu). FR and FI stay
	// as the last operation left them.
	uint32 x = 0;
	if (is_SNaN_bits(operand_fp_dw_RA::get(this, opcode)) || is_SNaN_bits(operand_fp_dw_RB::get(this, opcode))) {
		x = PPC_FPSCR_VXSNAN;
		if (OC && !FPSCR_VE_field::test(fpscr()))
			x |= PPC_FPSCR_VXVC;
	}
	else if (OC && c == 1)	// A quiet NaN
		x = PPC_FPSCR_VXVC;
	if (x)
		fpscr_raise(x);

	increment_pc(4);
}

/**
 *	Floating Convert to Integer Word instructions
 *
 *		RN		Rounding mode
 *		Rc		Predicate to record CR1
 **/

template< class RN, class Rc >
void powerpc_cpu::execute_fp_int_convert(uint32 opcode)
{
	const double b = operand_fp_RB::get(this, opcode);
	const uint32 r = RN::get(this, opcode);
	any_register d;

	// Section 3.3.6.1.1 and 8.2, fctiw: a NaN, an infinity or a rounded
	// value out of range is invalid (VXCVI), and FI and FR are then
	// cleared. Otherwise FI says the conversion was inexact, which sets XX,
	// and FR that it increased the magnitude. FPRF is left as it was.
	uint32 x = 0;
	uint32 fi = 0;
	double rv = 0;
	bool in_range = false;
	if (r == 1 && b >= -(double)0x80000000 && b <= (double)0x7fffffff) {
		// Toward zero (fctiwz, and fctiw under that mode): the integer
		// part is taken from the value's bits, which raises no host flag
		// and needs no change of the host's rounding mode
		union { double d; uint64 i; } u;
		u.d = b;
		const int e = (int)((u.i >> 52) & 0x7ff) - 1023;	// At most 31 (for -2^31) here
		if (e < 0)
			u.i &= UVAL64(0x8000000000000000);
		else
			u.i &= ~((UVAL64(1) << (52 - e)) - 1);
		rv = u.d;
		in_range = true;
	}
	else if (b >= -(double)0x80000000 && b <= (double)0x7fffffff) {
		// The rounding's own flags are not the guest's
		fp_host_flags_guard g;
		volatile double vb = b;
		volatile double vr;
#if defined mathlib_lrint
		int old_round = host_fegetround();
		host_fesetround(ppc_to_native_rounding_mode(r));
		vr = (double)mathlib_lrint(vb);
		host_fesetround(old_round);
#else
		switch (r) {
		case 0: vr = op_frin::apply(vb); break; // near
		case 1: vr = op_friz::apply(vb); break; // zero
		case 2: vr = op_frip::apply(vb); break; // +inf
		case 3: vr = op_frim::apply(vb); break; // -inf
		}
#endif
		rv = vr;
		g.take();
		in_range = rv >= -(double)0x80000000 && rv <= (double)0x7fffffff;
	}
	if (in_range) {
		d.j = (int32)rv;
		if (rv != b) {
			fi = PPC_FPSCR_FI;
			if (fabs(rv) > fabs(b))
				fi |= PPC_FPSCR_FR;
			x = PPC_FPSCR_XX;
		}
	}
	else {
		// NOTE: this catches infinity and NaN operands
		if (b > 0)
			d.j = 0x7fffffff;
		else
			d.j = 0x80000000;
		x = PPC_FPSCR_VXCVI;
		if (is_SNaN_bits(operand_fp_dw_RB::get(this, opcode)))
			x |= PPC_FPSCR_VXSNAN;
	}

	// FI and FR are this instruction's, not the last operation's
	fprf_sync();
	fp_last.kind = PPC_FP_NONE;
	fpscr() = (fpscr() & ~(PPC_FPSCR_FI | PPC_FPSCR_FR)) | fi;
	if (x)
		fpscr_raise(x);

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	// Commit result to output operand, unless the invalid operation is
	// enabled
	if (!((x & PPC_FPSCR_VX_ALL) && FPSCR_VE_field::test(fpscr())))
		operand_fp_RD::set(this, opcode, d.d);
	increment_pc(4);
}

/**
 *	Floating-point Round to Single
 *
 *		Rc		Predicate to record CR1
 **/

#ifndef FPCLASSIFY_RETURN_T
#ifdef __MINGW32__
#define FPCLASSIFY_RETURN_T int
#else
#define FPCLASSIFY_RETURN_T uint8
#endif
#endif

template< class FP >
void powerpc_cpu::fp_classify(FP x)
{
	uint32 c = fpscr() & ~FPSCR_FPRF_field::mask();
	FPCLASSIFY_RETURN_T fc = fpclassify(x);
	switch (fc) {
	case FP_NAN:
		c |= FPSCR_FPRF_FU_field::mask() | FPSCR_FPRF_C_field::mask();
		break;
	case FP_ZERO:
		c |= FPSCR_FPRF_FE_field::mask();
		if (signbit(x))
			c |= FPSCR_FPRF_C_field::mask();
		break;
	case FP_INFINITE:
		c |= FPSCR_FPRF_FU_field::mask();
		goto FL_FG_field;
	case FP_SUBNORMAL:
		c |= FPSCR_FPRF_C_field::mask();
		// fall-through
	case FP_NORMAL:
	  FL_FG_field:
		if (x < 0)
			c |= FPSCR_FPRF_FL_field::mask();
		else
			c |= FPSCR_FPRF_FG_field::mask();
		break;
	}
	fpscr() = c;
}

template< class Rc, bool FAST >
void powerpc_cpu::execute_fp_round(uint32 opcode)
{
	const double b = operand_fp_RB::get(this, opcode);
#if PPC_FP_ENABLES_ASSERT
	if (FAST) {
		if (fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE))
			fp_fast_handler_failed(opcode);
		fp_fast_count++;
	}
#endif

	// A signalling NaN is invalid; with VE set, frD and FPRF stay
	const bool snan = is_SNaN_bits(operand_fp_dw_RB::get(this, opcode));
	if (snan) {
		fprf_sync();
		fpscr_raise(PPC_FPSCR_VXSNAN);
		fp_last.kind = PPC_FP_CLEAR;
		if (FPSCR_VE_field::test(fpscr())) {
			if (Rc::test(opcode))
				record_cr1();
			increment_pc(4);
			return;
		}
	}

	// An enabled overflow or underflow, from frB outside the normal
	// singles (section D.4.1). FAST: decoded while OE and UE were clear,
	// as in execute_fp_arith.
	double adjusted;
	if (!FAST && !snan && (fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE)) && !(fabs(b) >= FLT_MIN && fabs(b) <= FLT_MAX) &&
		fp_deliver_adjusted(PPC_FP_FRSP, false, Rc::test(opcode), b, b, 0, &adjusted)) {
		operand_fp_RD::set(this, opcode, adjusted);
		increment_pc(4);
		return;
	}

	float d = (float)(FAST ? b : fp_after_test(b));
	// Tiny before rounding, as in fp_round_single_odd
	if (fabs((double)d) == FLT_MIN && fabs(b) < FLT_MIN)
		host_feraiseexcept(FE_UNDERFLOW);
	if (!snan)
		fp_note(PPC_FP_FRSP, b);

	// FPSCR[FPRF] is set to the class and sign of the result
	fp_classify(d);

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	// Commit result to output operand
	operand_fp_RD::set(this, opcode, (double)d);
	increment_pc(4);
}

/**
 *		System Call instruction
 **/

void powerpc_cpu::execute_syscall(uint32 opcode)
{
#ifdef SHEEPSHAVER
	// The NewWorld pseudo-kernel takes sc when it runs; it then sets pc itself
	if (execute_do_syscall && execute_do_syscall(this))
		return;
	// An illegal instruction here: execute_illegal() steps over it (with
	// ignoreillegal) or stops. It used to step 4 more, skipping the next
	// instruction.
	execute_illegal(opcode);
#else
	cr().set_so(0, execute_do_syscall && !execute_do_syscall(this));
	increment_pc(4);
#endif
}

/**
 *	Trap word (tw) and trap word immediate (twi)
 *
 *	The TO field picks the comparisons of rA with rB or SIMM that trap:
 *	0x10 signed less, 0x08 signed greater, 0x04 equal, 0x02 unsigned
 *	less, 0x01 unsigned greater. With none of them true, nothing happens.
 *	A trap goes the way of an illegal instruction: no program interrupt
 *	reaches the guest here.
 **/

void powerpc_cpu::execute_trap(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = (opcode >> 26) == 3 ? operand_SIMM::get(this, opcode) : operand_RB::get(this, opcode);
	const uint32 to = TO_field::extract(opcode);
	const bool trap = ((to & 0x10) && (int32)a < (int32)b)
		|| ((to & 0x08) && (int32)a > (int32)b)
		|| ((to & 0x04) && a == b)
		|| ((to & 0x02) && a < b)
		|| ((to & 0x01) && a > b);
	if (trap)
		execute_illegal(opcode);
	else
		increment_pc(4);
}

/**
 *		Instructions dealing with system registers
 **/

void powerpc_cpu::execute_mcrf(uint32 opcode)
{
	const int crfS = crfS_field::extract(opcode);
	const int crfD = crfD_field::extract(opcode);
	cr().set(crfD, cr().get(crfS));
	increment_pc(4);
}

void powerpc_cpu::execute_mcrfs(uint32 opcode)
{
	const int crfS = crfS_field::extract(opcode);
	const int crfD = crfD_field::extract(opcode);

	// The contents of FPSCR field crfS are copied to CR field crfD
	fpscr_sync();
	const uint32 m = 0xf << (28 - 4 * crfS);
	cr().set(crfD, (fpscr() & m) >> (28 - 4 * crfS));

	// All exception bits copied (except FEX and VX) are cleared in the
	// FPSCR, and FEX and VX follow
	fpscr() = ppc_fpscr_summary(fpscr() & ~(m & (PPC_FPSCR_FX | PPC_FPSCR_X_ALL)));

	increment_pc(4);
}

void powerpc_cpu::execute_mcrxr(uint32 opcode)
{
	const int crfD = crfD_field::extract(opcode);
	const uint32 x = xer().get();
	cr().set(crfD, x >> 28);
	xer().set(x & 0x0fffffff);
	increment_pc(4);
}

void powerpc_cpu::execute_mtcrf(uint32 opcode)
{
	uint32 mask = field2mask[CRM_field::extract(opcode)];
	cr().set((operand_RS::get(this, opcode) & mask) | (cr().get() & ~mask));
	increment_pc(4);
}

template< class FM, class RB, class Rc >
void powerpc_cpu::execute_mtfsf(uint32 opcode)
{
	const uint64 fsf = RB::get(this, opcode);
	const uint32 f = FM::get(this, opcode);
	uint32 m = field2mask[f];

	// New FR and FI replace the last operation's
	fprf_sync();
	if (m & (PPC_FPSCR_FR | PPC_FPSCR_FI))
		fp_last.kind = PPC_FP_NONE;
	fpscr_sync();

	// FPSCR[FX] is altered only if FM[0] = 1
	if ((f & 0x80) == 0)
		m &= ~FPSCR_FX_field::mask();

	// The mtfsf instruction cannot alter FPSCR[FEX] nor FPSCR[VX]
	// explicitly: they follow the other bits. FX is not set implicitly.
	const uint32 v = fsf & m & ~(PPC_FPSCR_FEX | PPC_FPSCR_VX);
	fpscr() = ppc_fpscr_summary((fpscr() & ~m) | v);
	fp_enables_written();

	// Update native FP control word
	if (m & FPSCR_RN_field::mask())
		host_fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class RB, class Rc >
void powerpc_cpu::execute_mtfsfi(uint32 opcode)
{
	const uint32 crfD = crfD_field::extract(opcode);
	const uint32 m = 0xf << (4 * (7 - crfD));

	// New FR and FI replace the last operation's
	fprf_sync();
	if (m & (PPC_FPSCR_FR | PPC_FPSCR_FI))
		fp_last.kind = PPC_FP_NONE;
	fpscr_sync();

	// IMM is placed into field crfD, and FPSCR[FX] is altered only if
	// crfD = 0, and then set from IMM[0] (section 8.2, mtfsfi). FEX and VX
	// cannot be set explicitly: they follow the other bits. IMM comes as
	// its 4 bits, so it moves up to the field first: unmoved, it met the
	// mask only for crfD = 7 (RN), and every other field was cleared.
	const uint32 v = (RB::get(this, opcode) << (4 * (7 - crfD))) & m & ~(PPC_FPSCR_FEX | PPC_FPSCR_VX);
	fpscr() = ppc_fpscr_summary((fpscr() & ~m) | v);
	fp_enables_written();

	// Update native FP control word
	if (m & FPSCR_RN_field::mask())
		host_fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class RB, class Rc >
void powerpc_cpu::execute_mtfsb(uint32 opcode)
{
	const bool set_bit = RB::get(this, opcode);

	// The mtfsb0 and mtfsb1 instructions cannot alter FPSCR[FEX] nor FPSCR[VX] explicitly
	uint32 m = 1 << (31 - crbD_field::extract(opcode));
	m &= ~(FPSCR_FEX_field::mask() | FPSCR_VX_field::mask());

	// Bit crbD of the FPSCR is set or clear. mtfsb1 also sets FX when an
	// exception bit goes from 0 to 1 (section 8.2, mtfsb1).
	fpscr_sync();
	if (set_bit)
		fpscr_raise(m);
	else
		fpscr() = ppc_fpscr_summary(fpscr() & ~m);
	fp_enables_written();

	// Update native FP control word if FPSCR[RN] changed
	if (m & FPSCR_RN_field::mask())
		host_fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class Rc >
void powerpc_cpu::execute_mffs(uint32 opcode)
{
	// Move FPSCR to FPR(FRD)
	fpscr_sync();
	operand_fp_dw_RD::set(this, opcode, fpscr());

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

void powerpc_cpu::execute_mfmsr(uint32 opcode)
{
	operand_RD::set(this, opcode, 0xf072);
	increment_pc(4);
}

template< class SPR >
void powerpc_cpu::execute_mfspr(uint32 opcode)
{
	const uint32 spr = SPR::get(this, opcode);
	uint32 d;
	switch (spr) {
	case powerpc_registers::SPR_XER:	d = xer().get();break;
	case powerpc_registers::SPR_LR:		d = lr();		break;
	case powerpc_registers::SPR_CTR:	d = ctr();		break;
	case powerpc_registers::SPR_VRSAVE:	d = vrsave();	break;
#ifdef SHEEPSHAVER
	case powerpc_registers::SPR_SDR1:	d = 0xdead001f;	break;
	case powerpc_registers::SPR_PVR: {
		extern uint32 PVR;
		d = PVR;
		break;
	}
	default: d = 0;
#else
	default: execute_illegal(opcode);
#endif
	}
	operand_RD::set(this, opcode, d);
	increment_pc(4);
}

template< class SPR >
void powerpc_cpu::execute_mtspr(uint32 opcode)
{
	const uint32 spr = SPR::get(this, opcode);
	const uint32 s = operand_RS::get(this, opcode);

	switch (spr) {
	case powerpc_registers::SPR_XER:	xer().set(s);	break;
	case powerpc_registers::SPR_LR:		lr() = s;		break;
	case powerpc_registers::SPR_CTR:	ctr() = s;		break;
	case powerpc_registers::SPR_VRSAVE:	vrsave() = s;	break;
#ifndef SHEEPSHAVER
	default: execute_illegal(opcode);
#endif
	}

	increment_pc(4);
}

// Compute with 96 bit intermediate result: (a * b) / c
#ifndef SHEEPSHAVER
static uint64 muldiv64(uint64 a, uint32 b, uint32 c)
{
	union {
		uint64 ll;
		struct {
#ifdef WORDS_BIGENDIAN
			uint32 high, low;
#else
			uint32 low, high;
#endif
		} l;
	} u, res;

	u.ll = a;
	uint64 rl = (uint64)u.l.low * (uint64)b;
	uint64 rh = (uint64)u.l.high * (uint64)b;
	rh += (rl >> 32);
	res.l.high = rh / c;
	res.l.low = (((rh % c) << 32) + (rl & 0xffffffff)) / c;
	return res.ll;
}
#endif

static inline uint64 get_tb_ticks(void)
{
	uint64 ticks;
#ifdef SHEEPSHAVER
	ticks = GuestTimebase();
#else
	const uint32 TBFreq = 25 * 1000 * 1000; // 25 MHz
	ticks = muldiv64((uint64)clock(), TBFreq, CLOCKS_PER_SEC);
#endif
	return ticks;
}

template< class TBR >
void powerpc_cpu::execute_mftbr(uint32 opcode)
{
	uint32 tbr = TBR::get(this, opcode);
	uint32 d = 0;
	switch (tbr) {
	case 268: d = (uint32)get_tb_ticks(); break;
	case 269: d = (get_tb_ticks() >> 32); break;
	default: execute_illegal(opcode);
	}
	operand_RD::set(this, opcode, d);
	increment_pc(4);
}

/**
 *		Instruction cache management
 **/

void powerpc_cpu::execute_invalidate_cache_range()
{
	if (cache_range.start != cache_range.end) {
		invalidate_cache_range(cache_range.start, cache_range.end);
		cache_range.start = cache_range.end = 0;
	}
}

template< class RA, class RB >
void powerpc_cpu::execute_icbi(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	add_icbi_line(ea);
	increment_pc(4);
}

void powerpc_cpu::execute_isync(uint32 opcode)
{
	execute_invalidate_cache_range();
	increment_pc(4);
}

/**
 *		(Fake) data cache management
 **/

template< class RA, class RB >
void powerpc_cpu::execute_dcbz(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	vm_memset(ea - (ea % 32), 0, 32);
	NOTE_STORE(ea - (ea % 32), 32);
	increment_pc(4);
}

/**
 *		Vector load/store instructions
 **/

template< bool SL >
void powerpc_cpu::execute_vector_load_for_shift(uint32 opcode)
{
	const uint32 ra = operand_RA_or_0::get(this, opcode);
	const uint32 rb = operand_RB::get(this, opcode);
	const uint32 ea = ra + rb;
	powerpc_vr & vD = vr(vD_field::extract(opcode));
	int j = SL ? (ea & 0xf) : (0x10 - (ea & 0xf));
	for (int i = 0; i < 16; i++)
		vD.b[ev_mixed::byte_element(i)] = j++;
	increment_pc(4);
}

template< class VD, class RA, class RB >
void powerpc_cpu::execute_vector_load(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	switch (VD::element_size) {
	case 1:
		VD::set_element(vD, (ea & 0x0f), vm_read_memory_1(ea));
		break;
	case 2:
		VD::set_element(vD, ((ea >> 1) & 0x07), vm_read_memory_2(ea & ~1));
		break;
	case 4:
		VD::set_element(vD, ((ea >> 2) & 0x03), vm_read_memory_4(ea & ~3));
		break;
	case 8:
		ea &= ~15;
		vD.w[0] = vm_read_memory_4(ea +  0);
		vD.w[1] = vm_read_memory_4(ea +  4);
		vD.w[2] = vm_read_memory_4(ea +  8);
		vD.w[3] = vm_read_memory_4(ea + 12);
		break;
	}
	increment_pc(4);
}

template< class VS, class RA, class RB >
void powerpc_cpu::execute_vector_store(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	typename VS::type & vS = VS::ref(this, opcode);
	switch (VS::element_size) {
	case 1:
		vm_write_memory_1(ea, VS::get_element(vS, (ea & 0x0f)));
		NOTE_STORE(ea, 1);
		break;
	case 2:
		vm_write_memory_2(ea & ~1, VS::get_element(vS, ((ea >> 1) & 0x07)));
		NOTE_STORE(ea & ~1, 2);
		break;
	case 4:
		vm_write_memory_4(ea & ~3, VS::get_element(vS, ((ea >> 2) & 0x03)));
		NOTE_STORE(ea & ~3, 4);
		break;
	case 8:
		ea &= ~15;
		vm_write_memory_4(ea +  0, vS.w[0]);
		vm_write_memory_4(ea +  4, vS.w[1]);
		vm_write_memory_4(ea +  8, vS.w[2]);
		vm_write_memory_4(ea + 12, vS.w[3]);
		NOTE_STORE(ea, 16);
		break;
	}
	increment_pc(4);
}

/**
 *	Vector arithmetic
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		Rc		Predicate to record CR6
 *		C1		If recording CR6, do we check for '1' bits in vD?
 **/

/**
 *	Element-wise saturating add and subtract by NEON, where the host has
 *	it (ppc-altivec-sat.hpp): value is set for the operand types that have a
 *	routine, and run() then does the instruction. Elsewhere, and for the
 *	other instructions, the scalar loop does it.
 **/

template< class OP, class VD, class VA, class VB >
struct vector_sat_neon {
	static const bool value = false;
	template< class D, class A, class B >
	static inline bool run(D &, A const &, B const &) { return false; }
};

#if PPC_ALTIVEC_SAT_SIMD
#define VECTOR_SAT_NEON(OP, VD, VA, VB, FN) \
template<> struct vector_sat_neon<OP, VD, VA, VB> { \
	static const bool value = true; \
	static inline bool run(powerpc_vr &d, powerpc_vr const &a, powerpc_vr const &b) \
		{ return altivec_sat::FN(d.b, a.b, b.b); } \
}
VECTOR_SAT_NEON(op_add, operand_vD_V16QI_SAT<uint8>, operand_vA_V16QI_SAT<uint8>, operand_vB_V16QI_SAT<uint8>, u8_add);
VECTOR_SAT_NEON(op_add, operand_vD_V16QI_SAT<int8>, operand_vA_V16QI_SAT<int8>, operand_vB_V16QI_SAT<int8>, s8_add);
VECTOR_SAT_NEON(op_add, operand_vD_V8HI_SAT<uint16>, operand_vA_V8HI_SAT<uint16>, operand_vB_V8HI_SAT<uint16>, u16_add);
VECTOR_SAT_NEON(op_add, operand_vD_V8HI_SAT<int16>, operand_vA_V8HI_SAT<int16>, operand_vB_V8HI_SAT<int16>, s16_add);
VECTOR_SAT_NEON(op_add_64, operand_vD_V4SI_SAT<uint32>, operand_vA_V4SI_SAT<uint32>, operand_vB_V4SI_SAT<uint32>, u32_add);
VECTOR_SAT_NEON(op_add_64, operand_vD_V4SI_SAT<int32>, operand_vA_V4SI_SAT<int32>, operand_vB_V4SI_SAT<int32>, s32_add);
VECTOR_SAT_NEON(op_sub, operand_vD_V16QI_SAT<uint8>, operand_vA_V16QI_SAT<uint8>, operand_vB_V16QI_SAT<uint8>, u8_sub);
VECTOR_SAT_NEON(op_sub, operand_vD_V16QI_SAT<int8>, operand_vA_V16QI_SAT<int8>, operand_vB_V16QI_SAT<int8>, s8_sub);
VECTOR_SAT_NEON(op_sub, operand_vD_V8HI_SAT<uint16>, operand_vA_V8HI_SAT<uint16>, operand_vB_V8HI_SAT<uint16>, u16_sub);
VECTOR_SAT_NEON(op_sub, operand_vD_V8HI_SAT<int16>, operand_vA_V8HI_SAT<int16>, operand_vB_V8HI_SAT<int16>, s16_sub);
VECTOR_SAT_NEON(op_sub_64, operand_vD_V4SI_SAT<uint32>, operand_vA_V4SI_SAT<uint32>, operand_vB_V4SI_SAT<uint32>, u32_sub);
VECTOR_SAT_NEON(op_sub_64, operand_vD_V4SI_SAT<int32>, operand_vA_V4SI_SAT<int32>, operand_vB_V4SI_SAT<int32>, s32_sub);
#undef VECTOR_SAT_NEON
#endif

/**
 *	Element-wise integer add, subtract, logic and compare by SSE2, where
 *	the host has it (ppc-altivec-int.hpp): as for the NEON routines above,
 *	value is set for the operand types that have a routine. CR6 is still
 *	recorded from the result by execute_vector_arith.
 **/

template< class OP, class VD, class VA, class VB >
struct vector_int_sse2 {
	static const bool value = false;
	template< class D, class A, class B >
	static inline void run(D &, A const &, B const &) { }
};

#if PPC_ALTIVEC_INT_SSE2
#define VECTOR_INT_SSE2(OP, VD, VA, VB, FN) \
template<> struct vector_int_sse2<OP, VD, VA, VB> { \
	static const bool value = true; \
	static inline void run(powerpc_vr &d, powerpc_vr const &a, powerpc_vr const &b) \
		{ altivec_int::FN(d.b, a.b, b.b); } \
}
VECTOR_INT_SSE2(op_add, operand_vD_V4SI, operand_vA_V4SI, operand_vB_V4SI, add_w);
#undef VECTOR_INT_SSE2
#endif

template< class OP, class VD, class VA, class VB, class VC, class Rc, int C1 >
void powerpc_cpu::execute_vector_arith(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	// vcfsx, vcfux, vctsxs and vctuxs: their host flags are no FPSCR bits
	// (the vector instructions change none)
	const bool fp = std::is_floating_point<typename VD::element_type>::value ||
		std::is_floating_point<typename VA::element_type>::value ||
		std::is_floating_point<typename VB::element_type>::value;
	const int flags_before = fp ? host_fetestexcept(FP_HOST_FLAGS) : 0;

	if (vector_sat_neon<OP, VD, VA, VB>::value) {
		if (vector_sat_neon<OP, VD, VA, VB>::run(vD, vA, vB))
			vscr().set_sat(1);
	} else if (vector_int_sse2<OP, VD, VA, VB>::value) {
		vector_int_sse2<OP, VD, VA, VB>::run(vD, vA, vB);
	} else
	for (int i = 0; i < n_elements; i++) {
		const typename VA::element_type a = VA::get_element(vA, i);
		const typename VB::element_type b = VB::get_element(vB, i);
		const typename VC::element_type c = VC::get_element(vC, i);
		typename VD::element_type d = op_apply<typename VD::element_type, OP, VA, VB, VC>::apply(a, b, c);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}
	if (fp) {
		febarrier();
		const int raised = host_fetestexcept(FP_HOST_FLAGS) & ~flags_before;
		if (raised)
			host_feclearexcept(raised);
	}

	// Propagate all conditions to CR6
	if (Rc::test(opcode))
		record_cr6(vD, C1);

	increment_pc(4);
}

/**
 *	Vector floating-point arithmetic and compares, with VSCR[NJ], NaN
 *	precedence and the default NaN as the AltiVec manual gives them (see
 *	ppc-altivec-fp.hpp). The AArch64 JIT's helper computes them there too.
 **/

void powerpc_cpu::execute_vector_fp(uint32 opcode)
{
	const int kind = altivec_fp::kind_of(opcode);
	powerpc_vr & vD = vr(vD_field::extract(opcode));
	// The vector instructions change no FPSCR bit: their host flags go
	fp_host_flags_guard g;
	altivec_fp::compute(kind,
						vr(vA_field::extract(opcode)).w,
						vr(vB_field::extract(opcode)).w,
						vr(vC_field::extract(opcode)).w,
						vD.w, vscr().get_nj() != 0);
	g.take();

	// vcmpbfp. sets only the all-zero bit of CR6
	if (altivec_fp::is_compare(kind) && vRc_field::test(opcode))
		record_cr6(vD, kind != altivec_fp::VCMPBFP);

	increment_pc(4);
}

#if PPC_MSUM_NEON
/* The non-saturating multiply-sums on NEON. Element i of a source is
 * the i-th byte or halfword in memory, as the scalar loop reads it, and
 * a word of the result sums the four (or two) products of its own
 * elements, modulo 2^32, as the scalar loop does. The inputs are all
 * loaded before the result is stored, so vD may be vA, vB or vC. */

// vmsumubm: unsigned bytes; products fit 16 bits, sums 32
static inline void msum_neon_ubm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const uint8x16_t va = vld1q_u8(a.b), vb = vld1q_u8(b.b);
	const uint16x8_t lo = vmull_u8(vget_low_u8(va), vget_low_u8(vb));
	const uint16x8_t hi = vmull_high_u8(va, vb);
	const uint32x4_t s = vpaddq_u32(vpaddlq_u16(lo), vpaddlq_u16(hi));
	vst1q_u32(d.w, vaddq_u32(s, vld1q_u32(c.w)));
}

// vmsummbm: signed bytes of vA, unsigned bytes of vB. Both widen to
// signed halfwords, whose products (within 16 bits) fit 32 bits.
static inline void msum_neon_mbm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const int8x16_t va = vld1q_s8((const int8_t *)a.b);
	const uint8x16_t vb = vld1q_u8(b.b);
	const int16x8_t a_lo = vmovl_s8(vget_low_s8(va)), a_hi = vmovl_high_s8(va);
	const int16x8_t b_lo = vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(vb)));
	const int16x8_t b_hi = vreinterpretq_s16_u16(vmovl_high_u8(vb));
	const int32x4_t p0 = vmull_s16(vget_low_s16(a_lo), vget_low_s16(b_lo));
	const int32x4_t p1 = vmull_high_s16(a_lo, b_lo);
	const int32x4_t p2 = vmull_s16(vget_low_s16(a_hi), vget_low_s16(b_hi));
	const int32x4_t p3 = vmull_high_s16(a_hi, b_hi);
	const int32x4_t s = vpaddq_s32(vpaddq_s32(p0, p1), vpaddq_s32(p2, p3));
	vst1q_u32(d.w, vaddq_u32(vreinterpretq_u32_s32(s), vld1q_u32(c.w)));
}

// Which NEON routine a mixed-arithmetic instantiation uses: 0 for none.
// The destination must be a plain word vector too: the saturating forms
// (vmsumuhs, vmsumshs) share their sources' types, and take the scalar loop.
template< class VD, class VA, class VB > struct msum_neon_kind { enum { value = 0 }; };
template<> struct msum_neon_kind<operand_vD_V4SI, operand_vA_V16QI, operand_vB_V16QI> { enum { value = 1 }; };
template<> struct msum_neon_kind<operand_vD_V4SI, operand_vA_V16QI_SAT<int8>, operand_vB_V16QI_SAT<uint8>> { enum { value = 4 }; };
#endif

#if PPC_MSUM_SSE2
/* The same sums on SSE2. Byte products go through pmaddwd on zero- or
 * sign-extended halfwords: a byte product fits 16 bits and the pair sums
 * fit 32, so the result is exact. Words of the result are the sums of
 * the four bytes of each group; the pair sums of two halves of 8 halfwords
 * come out as q_lo = [p0+p1, p2+p3, p4+p5, p6+p7] and q_hi likewise,
 * and the even and odd lanes of the two are added to give the words. */

// Words 0..3 from the pair sums of the low and high 8 halfwords (see above)
static inline __m128i msum_sse2_fold(__m128i q_lo, __m128i q_hi)
{
	const __m128i ev = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(q_lo), _mm_castsi128_ps(q_hi), _MM_SHUFFLE(2, 0, 2, 0)));
	const __m128i od = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(q_lo), _mm_castsi128_ps(q_hi), _MM_SHUFFLE(3, 1, 3, 1)));
	return _mm_add_epi32(ev, od);
}

// vmsumubm: unsigned bytes
static inline void msum_sse2_ubm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const __m128i z = _mm_setzero_si128();
	const __m128i va = _mm_loadu_si128((const __m128i *)a.b), vb = _mm_loadu_si128((const __m128i *)b.b);
	const __m128i q_lo = _mm_madd_epi16(_mm_unpacklo_epi8(va, z), _mm_unpacklo_epi8(vb, z));
	const __m128i q_hi = _mm_madd_epi16(_mm_unpackhi_epi8(va, z), _mm_unpackhi_epi8(vb, z));
	const __m128i s = _mm_add_epi32(msum_sse2_fold(q_lo, q_hi), _mm_loadu_si128((const __m128i *)c.w));
	_mm_storeu_si128((__m128i *)d.w, s);
}

// vmsummbm: signed bytes of vA, unsigned bytes of vB
static inline void msum_sse2_mbm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const __m128i z = _mm_setzero_si128();
	const __m128i va = _mm_loadu_si128((const __m128i *)a.b), vb = _mm_loadu_si128((const __m128i *)b.b);
	// Sign-extend vA's bytes: x*256 + x, arithmetic shift back down
	const __m128i a_lo = _mm_srai_epi16(_mm_unpacklo_epi8(va, va), 8);
	const __m128i a_hi = _mm_srai_epi16(_mm_unpackhi_epi8(va, va), 8);
	const __m128i q_lo = _mm_madd_epi16(a_lo, _mm_unpacklo_epi8(vb, z));
	const __m128i q_hi = _mm_madd_epi16(a_hi, _mm_unpackhi_epi8(vb, z));
	const __m128i s = _mm_add_epi32(msum_sse2_fold(q_lo, q_hi), _mm_loadu_si128((const __m128i *)c.w));
	_mm_storeu_si128((__m128i *)d.w, s);
}

// vmsumshm: signed halfwords. Each word is the pair sum pmaddwd gives;
// its one overflow (both products 2^30) wraps as the modular sum does.
static inline void msum_sse2_shm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a.h), vb = _mm_loadu_si128((const __m128i *)b.h);
	const __m128i s = _mm_add_epi32(_mm_madd_epi16(va, vb), _mm_loadu_si128((const __m128i *)c.w));
	_mm_storeu_si128((__m128i *)d.w, s);
}

// vmsumuhm: unsigned halfwords. The low and high halves of each product
// make its 32 bits (unsigned), and the pairs of products are summed.
static inline void msum_sse2_uhm(const powerpc_vr &a, const powerpc_vr &b, const powerpc_vr &c, powerpc_vr &d)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a.h), vb = _mm_loadu_si128((const __m128i *)b.h);
	const __m128i lo = _mm_mullo_epi16(va, vb), hi = _mm_mulhi_epu16(va, vb);
	const __m128i p0 = _mm_unpacklo_epi16(lo, hi), p1 = _mm_unpackhi_epi16(lo, hi);
	const __m128i s = _mm_add_epi32(msum_sse2_fold(p0, p1), _mm_loadu_si128((const __m128i *)c.w));
	_mm_storeu_si128((__m128i *)d.w, s);
}

// Which SSE2 routine a mixed-arithmetic instantiation uses: 0 for none
template< class VD, class VA, class VB > struct msum_sse2_kind { enum { value = 0 }; };
template<> struct msum_sse2_kind<operand_vD_V4SI, operand_vA_V16QI, operand_vB_V16QI> { enum { value = 1 }; };
template<> struct msum_sse2_kind<operand_vD_V4SI, operand_vA_V16QI_SAT<int8>, operand_vB_V16QI_SAT<uint8>> { enum { value = 2 }; };
template<> struct msum_sse2_kind<operand_vD_V4SI, operand_vA_V8HI_SAT<int16>, operand_vB_V8HI_SAT<int16>> { enum { value = 3 }; };
template<> struct msum_sse2_kind<operand_vD_V4SI, operand_vA_V8HI, operand_vB_V8HI> { enum { value = 4 }; };
#endif

/**
 *	Vector mixed arithmetic
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 **/

template< class OP, class VD, class VA, class VB, class VC >
void powerpc_cpu::execute_vector_arith_mixed(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
#if PPC_MSUM_NEON
	const int neon = msum_neon_kind<VD, VA, VB>::value;
	if (neon != 0) {
		switch (neon) {
		case 1: msum_neon_ubm(vA, vB, vC, vD); break;
		default: msum_neon_mbm(vA, vB, vC, vD); break;
		}
		increment_pc(4);
		return;
	}
#endif
#if PPC_MSUM_SSE2
	const int sse2 = msum_sse2_kind<VD, VA, VB>::value;
	if (sse2 != 0) {
		switch (sse2) {
		case 1: msum_sse2_ubm(vA, vB, vC, vD); break;
		case 2: msum_sse2_mbm(vA, vB, vC, vD); break;
		case 3: msum_sse2_shm(vA, vB, vC, vD); break;
		default: msum_sse2_uhm(vA, vB, vC, vD); break;
		}
		increment_pc(4);
		return;
	}
#endif

	const int n_elements = 16 / VD::element_size;
	const int n_sub_elements = 4 / VA::element_size;

	for (int i = 0; i < n_elements; i++) {
		const typename VC::element_type c = VC::get_element(vC, i);
		typename VD::element_type d = c;
		for (int j = 0; j < n_sub_elements; j++) {
			const typename VA::element_type a = VA::get_element(vA, i * n_sub_elements + j);
			const typename VB::element_type b = VB::get_element(vB, i * n_sub_elements + j);
			d += op_apply<typename VD::element_type, OP, VA, VB, null_vector_operand>::apply(a, b, c);
		}
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	increment_pc(4);
}

/**
 *	Vector odd/even arithmetic
 *
 *		ODD		Flag: are we computing every odd element?
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 **/

template< int ODD, class OP, class VD, class VA, class VB, class VC >
void powerpc_cpu::execute_vector_arith_odd(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	for (int i = 0; i < n_elements; i++) {
		const typename VA::element_type a = VA::get_element(vA, (i * 2) + ODD);
		const typename VB::element_type b = VB::get_element(vB, (i * 2) + ODD);
		const typename VC::element_type c = VC::get_element(vC, (i * 2) + ODD);
		typename VD::element_type d = op_apply<typename VD::element_type, OP, VA, VB, VC>::apply(a, b, c);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	increment_pc(4);
}

/**
 *	Vector merge instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		LO		Flag: use lower part of element
 **/

template< class VD, class VA, class VB, int LO >
void powerpc_cpu::execute_vector_merge(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	// vD may also be a source: build the result, then write it
	typename VD::type r;
	for (int i = 0; i < n_elements; i += 2) {
		VD::set_element(r, i    , VA::get_element(vA, (i / 2) + LO * (n_elements / 2)));
		VD::set_element(r, i + 1, VB::get_element(vB, (i / 2) + LO * (n_elements / 2)));
	}
	vD = r;

	increment_pc(4);
}

/**
 *	Vector pack/unpack instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		LO		Flag: use lower part of element
 **/

/**
 *	The NEON routines for the packs (ppc-altivec-sat.hpp). A pack's lanes
 *	are narrowed in host order; the permutations below put each byte where
 *	the register's mapping (ev_mixed) wants it. Elsewhere the loop does it.
 **/

struct vector_pack_perms {
	uint8 h2b[16];		// bytes from halves: byte j of vD from element j of vA, vB
	uint8 w2h[16];		// halves from words: half j of vD from word j of vA, vB
	vector_pack_perms() {
		for (int j = 0; j < 16; j++)
			h2b[ev_mixed::byte_element(j)] = (uint8)(j < 8 ? ev_mixed::half_element(j) : 8 + ev_mixed::half_element(j - 8));
		for (int j = 0; j < 8; j++) {
			const int h = ev_mixed::half_element(j);
			w2h[2 * h] = (uint8)(2 * j);
			w2h[2 * h + 1] = (uint8)(2 * j + 1);
		}
	}
};
static const vector_pack_perms pack_perms;

template< class VD, class VA, class VB >
struct vector_pack_neon {
	static const bool value = false;
	template< class D, class A, class B >
	static inline bool run(D &, A const &, B const &) { return false; }
};

#if PPC_ALTIVEC_SAT_SIMD
#define VECTOR_PACK_NEON(VD, VA, VB, FN, PERM) \
template<> struct vector_pack_neon<VD, VA, VB> { \
	static const bool value = true; \
	static inline bool run(powerpc_vr &d, powerpc_vr const &a, powerpc_vr const &b) \
		{ return altivec_sat::FN(d.b, a.b, b.b, pack_perms.PERM); } \
}
VECTOR_PACK_NEON(operand_vD_V16QIm, operand_vA_V8HIm, operand_vB_V8HIm, pk_uh_um, h2b);
VECTOR_PACK_NEON(operand_vD_V16QIm_SAT<int8>, operand_vA_V8HIm, operand_vB_V8HIm, pk_sh_ss, h2b);
VECTOR_PACK_NEON(operand_vD_V16QIm_SAT<uint8>, operand_vA_V8HIm, operand_vB_V8HIm, pk_sh_us, h2b);
VECTOR_PACK_NEON(operand_vD_V16QIm_USAT<uint8>, operand_vA_V8HIm, operand_vB_V8HIm, pk_uh_us, h2b);
VECTOR_PACK_NEON(operand_vD_V8HIm, operand_vA_V4SI, operand_vB_V4SI, pk_uw_um, w2h);
VECTOR_PACK_NEON(operand_vD_V8HIm_SAT<int16>, operand_vA_V4SI, operand_vB_V4SI, pk_sw_ss, w2h);
VECTOR_PACK_NEON(operand_vD_V8HIm_SAT<uint16>, operand_vA_V4SI, operand_vB_V4SI, pk_sw_us, w2h);
VECTOR_PACK_NEON(operand_vD_V8HIm_USAT<uint16>, operand_vA_V4SI, operand_vB_V4SI, pk_uw_us, w2h);
#undef VECTOR_PACK_NEON
#endif

template< class VD, class VA, class VB >
void powerpc_cpu::execute_vector_pack(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;
	const int n_pivot = n_elements / 2;

	if (vector_pack_neon<VD, VA, VB>::value) {
		if (vector_pack_neon<VD, VA, VB>::run(vD, vA, vB))
			vscr().set_sat(1);
	} else {
		// vD may also be a source: build the result, then write it
		typename VD::type r;
		for (int i = 0; i < n_elements; i++) {
			typename VD::element_type d;
			if (i < n_pivot)
				d = VA::get_element(vA, i);
			else
				d = VB::get_element(vB, i - n_pivot);
			if (VD::saturate(d))
				vscr().set_sat(1);
			VD::set_element(r, i, d);
		}
		vD = r;
	}

	increment_pc(4);
}

template< int LO, class VD, class VA >
void powerpc_cpu::execute_vector_unpack(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	// vD may also be a source: build the result, then write it
	typename VD::type r;
	for (int i = 0; i < n_elements; i++)
		VD::set_element(r, i, VA::get_element(vA, i + LO * n_elements));
	vD = r;

	increment_pc(4);
}

void powerpc_cpu::execute_vector_pack_pixel(uint32 opcode)
{
	powerpc_vr const & vA = vr(vA_field::extract(opcode));
	powerpc_vr const & vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	// vD may also be a source: build the result, then write it
	powerpc_vr r;
	for (int i = 0; i < 4; i++) {
		const uint32 a = vA.w[i];
		r.h[ev_mixed::half_element(i)] = ((a >> 9) & 0xfc00) | ((a >> 6) & 0x03e0) | ((a >> 3) & 0x001f);
		const uint32 b = vB.w[i];
		r.h[ev_mixed::half_element(i + 4)] = ((b >> 9) & 0xfc00) | ((b >> 6) & 0x03e0) | ((b >> 3) & 0x001f);
	}
	vD = r;

	increment_pc(4);
}

template< int LO >
void powerpc_cpu::execute_vector_unpack_pixel(uint32 opcode)
{
	powerpc_vr const & vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	// vD may also be a source: build the result, then write it
	powerpc_vr r;
	for (int i = 0; i < 4; i++) {
		const uint32 h = vB.h[ev_mixed::half_element(i + LO * 4)];
		r.w[i] = (((h & 0x8000) ? 0xff000000 : 0) |
				  ((h & 0x7c00) << 6) |
				  ((h & 0x03e0) << 3) |
				  (h & 0x001f));
	}
	vD = r;

	increment_pc(4);
}

/**
 *	Vector shift instructions
 *
 *		SD		Shift direction: left (-1), right (+1)
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		SH		Shift count operand
 **/

template< int SD >
void powerpc_cpu::execute_vector_shift(uint32 opcode)
{
	powerpc_vr const & vA = vr(vA_field::extract(opcode));
	powerpc_vr const & vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	// The contents of the low-order three bits of all byte
	// elements in vB must be identical to vB[125-127]; otherwise
	// the value placed into vD is undefined.
	const int sh = vB.b[ev_mixed::byte_element(15)] & 7;
	if (sh == 0) {
		for (int i = 0; i < 4; i++)
			vD.w[i] = vA.w[i];
	}
	else {
		uint32 prev_bits = 0;
		if (SD < 0) {
			for (int i = 3; i >= 0; i--) {
				uint32 next_bits = vA.w[i] >> (32 - sh);
				vD.w[i] = ((vA.w[i] << sh) | prev_bits);
				prev_bits = next_bits;
			}
		}
		else if (SD > 0) {
			for (int i = 0; i < 4; i++) {
				uint32 next_bits = vA.w[i] << (32 - sh);
				vD.w[i] = ((vA.w[i] >> sh) | prev_bits);
				prev_bits = next_bits;
			}
		}
	}

	increment_pc(4);
}

template< int SD, class VD, class VA, class VB, class SH >
void powerpc_cpu::execute_vector_shift_octet(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);

	const int sh = SH::get(this, opcode);
	// vD may also be a source: build the result, then write it
	typename VD::type r;
	if (SD < 0) {
		for (int i = 0; i < 16; i++) {
			if (i + sh < 16)
				VD::set_element(r, i, VA::get_element(vA, i + sh));
			else
				VD::set_element(r, i, VB::get_element(vB, i - (16 - sh)));
		}
	}
	else if (SD > 0) {
		for (int i = 0; i < 16; i++) {
			if (i < sh)
				VD::set_element(r, i, VB::get_element(vB, 16 - (i - sh)));
			else
				VD::set_element(r, i, VA::get_element(vA, i - sh));
		}
	}
	vD = r;

	increment_pc(4);
}

/**
 *	Vector splat instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		IM		Immediate value to replicate
 **/

template< class OP, class VD, class VB, bool IM >
void powerpc_cpu::execute_vector_splat(uint32 opcode)
{
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	uint32 value;
	if (IM)
		value = OP::apply(vUIMM_field::extract(opcode));
	else {
		typename VB::type const & vB = VB::const_ref(this, opcode);
		const int n = vUIMM_field::extract(opcode) & (n_elements - 1);
		value = OP::apply(VB::get_element(vB, n));
	}

	for (int i = 0; i < n_elements; i++)
		VD::set_element(vD, i, value);

	increment_pc(4);
}

/**
 *	Vector sum instructions
 *
 *		SZ		Size of destination vector elements
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 **/

template< int SZ, class VD, class VA, class VB >
void powerpc_cpu::execute_vector_sum(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	typename VD::element_type d;
	
	switch (SZ) {
	case 1: // vsum
		d = VB::get_element(vB, 3);
		for (int j = 0; j < 4; j++)
			d += VA::get_element(vA, j);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, 0, 0);
		VD::set_element(vD, 1, 0);
		VD::set_element(vD, 2, 0);
		VD::set_element(vD, 3, d);
		break;

	case 2: // vsum2
		for (int i = 0; i < 4; i += 2) {
			d = VB::get_element(vB, i + 1);
			for (int j = 0; j < 2; j++)
				d += VA::get_element(vA, i + j);
			if (VD::saturate(d))
				vscr().set_sat(1);
			VD::set_element(vD, i + 0, 0);
			VD::set_element(vD, i + 1, d);
		}
		break;

	case 4: // vsum4
		for (int i = 0; i < 4; i += 1) {
			d = VB::get_element(vB, i);
			const int n_elements = 4 / VA::element_size;
			for (int j = 0; j < n_elements; j++)
				d += VA::get_element(vA, i * n_elements + j);
			if (VD::saturate(d))
				vscr().set_sat(1);
			VD::set_element(vD, i, d);
		}
		break;
	}

	increment_pc(4);
}

/**
 *		Misc vector instructions
 **/

#if defined(__aarch64__) && !defined(WORDS_BIGENDIAN)
#include <arm_neon.h>
#endif

#if defined(__x86_64__) && !defined(WORDS_BIGENDIAN) && (defined(__GNUC__) || defined(__clang__))
#define PPC_VPERM_SSSE3 1
#include <tmmintrin.h>

// SSSE3 pshufb for vperm, compiled for SSSE3 alone so that the build needs
// no -mssse3; the caller checks the CPU first.
// The table is vA:vB, one pshufb per half, with the index (n ^ 3) & 0x1f
// as in the AArch64 path; bit 4 of the index picks the half.
__attribute__((target("ssse3")))
static void vperm_ssse3(const powerpc_vr & vA, const powerpc_vr & vB, const powerpc_vr & vC, powerpc_vr & vD)
{
	const __m128i a = _mm_loadu_si128((const __m128i *)vA.b);
	const __m128i b = _mm_loadu_si128((const __m128i *)vB.b);
	const __m128i c = _mm_loadu_si128((const __m128i *)vC.b);
	const __m128i idx = _mm_xor_si128(_mm_and_si128(c, _mm_set1_epi8(0x1f)), _mm_set1_epi8(0x03));
	const __m128i lo = _mm_shuffle_epi8(a, idx);
	const __m128i hi = _mm_shuffle_epi8(b, idx);
	const __m128i sel = _mm_cmpeq_epi8(_mm_and_si128(idx, _mm_set1_epi8(0x10)), _mm_set1_epi8(0x10));
	// All inputs are loaded before vD is stored, so vD may be a source
	const __m128i r = _mm_or_si128(_mm_and_si128(sel, hi), _mm_andnot_si128(sel, lo));
	_mm_storeu_si128((__m128i *)vD.b, r);
}

static bool vperm_cpu_has_ssse3()
{
	static const bool have = (__builtin_cpu_init(), __builtin_cpu_supports("ssse3"));
	return have;
}
#endif

void powerpc_cpu::execute_vector_permute(uint32 opcode)
{
	powerpc_vr const & vA = vr(vA_field::extract(opcode));
	powerpc_vr const & vB = vr(vB_field::extract(opcode));
	powerpc_vr const & vC = vr(vC_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

#if defined(__aarch64__) && !defined(WORDS_BIGENDIAN)
	// TBL over vA:vB. A host lane holds PPC byte i ^ 3 (ev_mixed), so the
	// table index for control byte n is (n ^ 3) & 0x1f: the same lane of
	// vA or vB as the loop below picks. All inputs load before vD is stored,
	// so vD may be a source.
	uint8x16x2_t table;
	table.val[0] = vld1q_u8(vA.b);
	table.val[1] = vld1q_u8(vB.b);
	const uint8x16_t control = vandq_u8(vld1q_u8(vC.b), vdupq_n_u8(0x1f));
	vst1q_u8(vD.b, vqtbl2q_u8(table, veorq_u8(control, vdupq_n_u8(0x03))));
#else
#ifdef PPC_VPERM_SSSE3
	if (vperm_cpu_has_ssse3()) {
		vperm_ssse3(vA, vB, vC, vD);
		increment_pc(4);
		return;
	}
#endif
	// vD may also be a source: build the result, then write it
	powerpc_vr r;
	for (int i = 0; i < 16; i++) {
		const int ei = ev_mixed::byte_element(i);
		const int n  = vC.b[ei] & 0x1f;
		const int en = ev_mixed::byte_element(n & 0xf);
		r.b[ei] = (n & 0x10) ? vB.b[en] : vA.b[en];
	}
	vD = r;
#endif

	increment_pc(4);
}

void powerpc_cpu::execute_mfvscr(uint32 opcode)
{
	const int vD = vD_field::extract(opcode);
	vr(vD).w[0] = 0;
	vr(vD).w[1] = 0;
	vr(vD).w[2] = 0;
	vr(vD).w[3] = vscr().get();
	increment_pc(4);
}

void powerpc_cpu::execute_mtvscr(uint32 opcode)
{
	const int vB = vB_field::extract(opcode);
	vscr().set(vr(vB).w[3]);
	increment_pc(4);
}

/**
 *		Explicit template instantiations
 **/

#include "ppc-execute-impl.cpp"
