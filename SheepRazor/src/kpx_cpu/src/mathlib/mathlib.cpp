/*
 *  mathlib.cpp - Math library wrapper
 *  Code largely derived from GNU libc
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *  Changed for SheepRazor: the x86-64 multiply-adds' way (FMA3 or not)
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
#include "mathlib/mathlib.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


/**
 *		Arch-dependent optimizations
 **/

#if defined(__i386__)
#include "mathlib/mathlib-i386.cpp"
#endif

#if defined(__x86_64__) && defined(__GNUC__)
#include <cpuid.h>

// The way of the multiply-adds (mathlib-x86_64.hpp): FMA3 where the host
// has it and the system keeps the AVX state, without which a VEX-encoded
// instruction faults (CPUID 1: ECX bit 12 FMA, 27 OSXSAVE, 28 AVX; XCR0
// bits 1 and 2, the XMM and YMM state); else rounded twice.
// SS_FMADD=libm or SS_FMADD=twice in the environment picks one of the others.
static int mathlib_check_fma(void)
{
	const char *e = getenv("SS_FMADD");
	if (e && strcmp(e, "libm") == 0)
		return MATHLIB_FMA_LIBM;
	if (e && strcmp(e, "twice") == 0)
		return MATHLIB_FMA_TWICE;
	unsigned int a, b, c, d;
	if (!__get_cpuid(1, &a, &b, &c, &d))
		return MATHLIB_FMA_TWICE;
	const unsigned int need = (1u << 12) | (1u << 27) | (1u << 28);
	if ((c & need) != need)
		return MATHLIB_FMA_TWICE;
	unsigned int lo, hi;
	__asm__ __volatile__ ("xgetbv" : "=a" (lo), "=d" (hi) : "c" (0));
	return (lo & 6) == 6 ? MATHLIB_FMA_FMA3 : MATHLIB_FMA_TWICE;
}
int mathlib_fma_way = mathlib_check_fma();
#endif


/**
 *		Helper functions
 **/

static void unimplemented(const char *function)
{
	fprintf(stderr, "MATHLIB: unimplemented function '%s', aborting execution\n", function);
	abort();
}


/**
 *		7.12.3.1  The fpclassify macro
 **/

int mathlib_fpclassifyf (float x)
{
	uint32 wx;
	int retval = FP_NORMAL;

	MATHLIB_GET_FLOAT_WORD (wx, x);
	wx &= 0x7fffffff;
	if (wx == 0)
		retval = FP_ZERO;
	else if (wx < 0x800000)
		retval = FP_SUBNORMAL;
	else if (wx >= 0x7f800000)
		retval = wx > 0x7f800000 ? FP_NAN : FP_INFINITE;

	return retval;
}

int mathlib_fpclassify (double x)
{
	uint32 hx, lx;
	int retval = FP_NORMAL;

	MATHLIB_EXTRACT_WORDS (hx, lx, x);
	lx |= hx & 0xfffff;
	hx &= 0x7ff00000;
	if ((hx | lx) == 0)
		retval = FP_ZERO;
	else if (hx == 0)
		retval = FP_SUBNORMAL;
	else if (hx == 0x7ff00000)
		retval = lx != 0 ? FP_NAN : FP_INFINITE;

	return retval;
}

int mathlib_fpclassifyl(long double x)
{
	unimplemented("fpclassifyl");
	return -1;
}


/**
 *		7.12.3.6  The signbit macro
 **/

int mathlib_signbitf (float x)
{
	int32 hx;

	MATHLIB_GET_FLOAT_WORD (hx, x);
	return hx & 0x80000000;
}

int mathlib_signbit (double x)
{
	int32 hx;

	MATHLIB_GET_HIGH_WORD (hx, x);
	return hx & 0x80000000;
}

int mathlib_signbitl(long double x)
{
	unimplemented("signbitl");
	return -1;
}


/**
 *		7.12.9.5  The lrint and llrint functions
 **/

#ifndef mathlib_lrint
long mathlib_lrint(double x)
{
	int32 j0;
	uint32 i0, i1;
	volatile double w;
	double t;
	long int result;
	int sx;

	static const double two52[2] = {
		 4.50359962737049600000e+15, /* 0x43300000, 0x00000000 */
		-4.50359962737049600000e+15, /* 0xC3300000, 0x00000000 */
	};

	MATHLIB_EXTRACT_WORDS (i0, i1, x);
	j0 = ((i0 >> 20) & 0x7ff) - 0x3ff;
	sx = i0 >> 31;
	i0 &= 0xfffff;
	i0 |= 0x100000;

	if (j0 < 20) {
		if (j0 < -1)
			return 0;
		else {
			w = two52[sx] + x;
			t = w - two52[sx];
			MATHLIB_EXTRACT_WORDS (i0, i1, t);
			j0 = ((i0 >> 20) & 0x7ff) - 0x3ff;
			i0 &= 0xfffff;
			i0 |= 0x100000;

			result = i0 >> (20 - j0);
		}
	}
	else if (j0 < (int32) (8 * sizeof (long int)) - 1) {
		if (j0 >= 52)
			result = ((long int) i0 << (j0 - 20)) | (i1 << (j0 - 52));
		else {
			w = two52[sx] + x;
			t = w - two52[sx];
			MATHLIB_EXTRACT_WORDS (i0, i1, t);
			j0 = ((i0 >> 20) & 0x7ff) - 0x3ff;
			i0 &= 0xfffff;
			i0 |= 0x100000;

			if (j0 == 20)
				result = (long int) i0;
			else
				result = ((long int) i0 << (j0 - 20)) | (i1 >> (52 - j0));
		}
	}
	else {
		/* The number is too large.  It is left implementation defined
		   what happens.  */
		return (long int) x;
	}

	return sx ? -result : result;
}
#endif


/**
 *		7.12.9.6  The round functions
 **/

float mathlib_roundf(float x)
{
	int32 i0, j0;
	static const float huge = 1.0e30;

	MATHLIB_GET_FLOAT_WORD (i0, x);
	j0 = ((i0 >> 23) & 0xff) - 0x7f;
	if (j0 < 23) {
		if (j0 < 0) {
			if (huge + x > 0.0F) {
				i0 &= 0x80000000;
				if (j0 == -1)
					i0 |= 0x3f800000;
			}
		}
		else {
			uint32 i = 0x007fffff >> j0;
			if ((i0 & i) == 0)
				/* X is integral.  */
				return x;
			if (huge + x > 0.0F) {
				/* Raise inexact if x != 0.  */
				i0 += 0x00400000 >> j0;
				i0 &= ~i;
			}
		}
    }
	else {
		if (j0 == 0x80)
			/* Inf or NaN.  */
			return x + x;
		else
			return x;
    }

	MATHLIB_SET_FLOAT_WORD (x, i0);
	return x;
}
