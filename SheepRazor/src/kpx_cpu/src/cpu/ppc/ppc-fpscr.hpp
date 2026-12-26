/*
 *  ppc-fpscr.hpp - FPSCR status bits: the record of the last FP operation
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud.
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
 *  The FPSCR's status bits follow the PowerPC Programming Environments
 *  Manual (32-bit), Table 2-4 (pp. 2-8 to 2-10) and section 3.3.6
 *  (pp. 3-35 to 3-44):
 *
 *  - Invalid operation and zero divide are found before the operation, by
 *    the interpreter and the JIT. They set their bits at once. With VE (or
 *    ZE for zero divide) set, frD and FPRF stay as they were.
 *  - Overflow, underflow and inexact are the host's own flags, which the
 *    operations raise as they go. They are read into OX, UX and XX when the
 *    FPSCR is next read (powerpc_cpu::fpscr_sync), and cleared there.
 *  - FI and FR describe the last operation that rounds. The operation
 *    leaves its kind and operands here; fpscr_sync computes the two bits
 *    again from them when they are needed.
 *  - FPRF, the class and sign of the last result, is written at once by
 *    the interpreter. The x86 JIT's own FP arithmetic (ppc-jit.cpp,
 *    gen_x86_fp_arith) leaves the result's bits beside the record and sets
 *    PPC_FP_FPRF in its kind instead: a read of the FPSCR in every FP
 *    instruction chains them through memory. powerpc_cpu::fprf_sync()
 *    works FPRF out from those bits, before the FPSCR is read and before
 *    an instruction that keeps FPRF, or changes part of it, replaces the
 *    record.
 *  - FX is set whenever an exception bit goes from 0 to 1; VX and FEX are
 *    the ORs of the bits they sum up.
 *  - With OE or UE set (enabled overflow or underflow), an operation that
 *    overflows or underflows delivers its result with the exponent adjusted
 *    (Table 3-14, p. 3-41; section 3.3.6.2.2 and Table 3-16, pp. 3-42 and
 *    3-43). With either set, every engine sends the arithmetic
 *    instructions to the interpreter's handler before computing anything
 *    (a test of the FPSCR in the usual case), and the handler works the
 *    adjusted result out (fp_adjusted_result in ppc-execute.cpp): the
 *    host's flags then hold only what earlier instructions raised, and an
 *    adjusted result that is exact sets no XX. No FP program interrupt is
 *    taken: the emulator delivers none. The dyngen JIT's precompiled ops
 *    (SS_JIT_FP_INLINE=0) leave the result unadjusted, as they leave FPRF,
 *    FR and FI, and so does fres, whose estimate can overflow or be tiny.
 */

#ifndef PPC_FPSCR_H
#define PPC_FPSCR_H

// The last FP operation that sets FI and FR. Kept after the members the
// Windows build's dyngen templates know (see ppc-cpu.hpp); the AArch64 JIT
// writes it at sheepshaver_jit_fp_last_offset() from the registers.
struct ppc_fp_record {
	uint32 kind;		// PPC_FP_*, with PPC_FP_SINGLE for single precision
	uint32 pad;
	double a, b, c;		// Operands, as the operation takes them
};

enum {
	PPC_FP_NONE		= 0,	// FI and FR are up to date in the FPSCR
	PPC_FP_CLEAR	= 1,	// FI and FR are to be cleared
	PPC_FP_ADD		= 2,	// a + b
	PPC_FP_SUB		= 3,	// a - b
	PPC_FP_MUL		= 4,	// a * b
	PPC_FP_DIV		= 5,	// a / b
	PPC_FP_MADD		= 6,	// a * b + c, fused
	PPC_FP_MSUB		= 7,	// a * b - c, fused
	PPC_FP_FRSP		= 8,	// a rounded to single
	PPC_FP_FCTIWZ	= 9,	// a converted to an integer toward zero, in range
	PPC_FP_SINGLE	= 0x10,	// The result is rounded to single
	PPC_FP_FPRF		= 0x20	// FPRF is to be worked out from powerpc_cpu::fp_fprf_bits
};

// FPRF (FPSCR bits 15 to 19: C, FL, FG, FE, FU) for the double with these
// bits, by Table 3-10. From the bits: no host FP operation, so no host flag
// is raised. A single-precision result is given as the double that holds
// it, which is of the same class unless the single is a denormal.
static inline uint32 ppc_fprf_of_bits(uint64 v)
{
	const uint32 exp = (uint32)(v >> 52) & 0x7ff;
	const bool frac = (v & UVAL64(0x000fffffffffffff)) != 0;
	const uint32 by_sign = (v >> 63) ? 0x8000 : 0x4000;	// FL or FG
	if (exp == 0x7ff)
		return frac ? 0x11000 : 0x1000 | by_sign;		// A quiet NaN; an infinity
	if (exp == 0)
		return frac ? 0x10000 | by_sign					// A denormal
					: (v >> 63) ? 0x12000 : 0x2000;		// A zero
	return by_sign;
}

// FPSCR bits (Table 2-4)
enum {
	PPC_FPSCR_FX		= 0x80000000,
	PPC_FPSCR_FEX		= 0x40000000,
	PPC_FPSCR_VX		= 0x20000000,
	PPC_FPSCR_OX		= 0x10000000,
	PPC_FPSCR_UX		= 0x08000000,
	PPC_FPSCR_ZX		= 0x04000000,
	PPC_FPSCR_XX		= 0x02000000,
	PPC_FPSCR_VXSNAN	= 0x01000000,
	PPC_FPSCR_VXISI		= 0x00800000,
	PPC_FPSCR_VXIDI		= 0x00400000,
	PPC_FPSCR_VXZDZ		= 0x00200000,
	PPC_FPSCR_VXIMZ		= 0x00100000,
	PPC_FPSCR_VXVC		= 0x00080000,
	PPC_FPSCR_FR		= 0x00040000,
	PPC_FPSCR_FI		= 0x00020000,
	PPC_FPSCR_VXSOFT	= 0x00000400,
	PPC_FPSCR_VXSQRT	= 0x00000200,
	PPC_FPSCR_VXCVI		= 0x00000100,
	PPC_FPSCR_VE		= 0x00000080,
	PPC_FPSCR_OE		= 0x00000040,
	PPC_FPSCR_UE		= 0x00000020,
	PPC_FPSCR_ZE		= 0x00000010,

	// The invalid operation bits that VX sums up
	PPC_FPSCR_VX_ALL	= 0x01f80700,
	// All exception bits: setting one of them sets FX
	PPC_FPSCR_X_ALL		= 0x1ff80700
};

// VX and FEX, from the other bits. An exception bit lies 22 bits above its
// enable bit: VX and VE, OX and OE, UX and UE, ZX and ZE, XX and XE.
static inline uint32 ppc_fpscr_summary(uint32 f)
{
	f &= ~(PPC_FPSCR_FEX | PPC_FPSCR_VX);
	if (f & PPC_FPSCR_VX_ALL)
		f |= PPC_FPSCR_VX;
	if ((f >> 22) & f & 0xf8)
		f |= PPC_FPSCR_FEX;
	return f;
}

// FPSCR with the bits in BITS set: FX too if one of them was clear
static inline uint32 ppc_fpscr_raise(uint32 f, uint32 bits)
{
	if (bits & ~f & PPC_FPSCR_X_ALL)
		f |= PPC_FPSCR_FX;
	return ppc_fpscr_summary(f | bits);
}

#endif /* PPC_FPSCR_H */
