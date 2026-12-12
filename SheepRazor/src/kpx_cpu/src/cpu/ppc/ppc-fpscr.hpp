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
 *  - FX is set whenever an exception bit goes from 0 to 1; VX and FEX are
 *    the ORs of the bits they sum up.
 *
 *  Open: with OE or UE set, the result is not rescaled (Tables 3-14 and
 *  3-16); OX and UX are set as with them clear.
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
	PPC_FP_SINGLE	= 0x10	// The result is rounded to single
};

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
