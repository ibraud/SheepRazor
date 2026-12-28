/*
 *  mathlib-x86_64.hpp - Math library wrapper, x86-64 specific code
 *  Code largely derived from GNU libc
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *  Changed for SheepRazor: the multiply-adds round once with FMA3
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

#ifndef MATHLIB_X86_64_H
#define MATHLIB_X86_64_H

// 7.12.9.5  The lrint and llrint functions
#if defined(__GNUC__)
#define mathlib_lrint(x)													\
({ long int __result;														\
   __asm__ __volatile__ ("cvtsd2si %1, %0" : "=r" (__result) : "x" (x));	\
  __result; })
#endif

// x * y + z and x * y - z. PowerPC's multiply-adds round once (section
// 4.6.5.2), as C's fma() does. mathlib_fma_way, set at start-up
// (mathlib.cpp), says how they are done here:
// - MATHLIB_FMA_FMA3: the host's FMA3 instruction, which rounds once;
// - MATHLIB_FMA_LIBM: the C library's fma(), which rounds once too but is
//   slow, and which the JIT leaves them to (SS_FMADD=libm);
// - MATHLIB_FMA_TWICE: the product rounded, then the sum, as before
//   2026-12-27: the way of a host without FMA3, where fma() would make
//   compiled code with multiply-adds several times slower, and of
//   SS_FMADD=twice. The last bit can then differ from PowerPC's.
// The asm is volatile, as its result depends on MXCSR's rounding mode,
// which the compiler does not see.
#if defined(__GNUC__)
enum { MATHLIB_FMA_TWICE, MATHLIB_FMA_FMA3, MATHLIB_FMA_LIBM };
extern int mathlib_fma_way;
static inline int mathlib_fmadd_way(void)
{
	return mathlib_fma_way;
}
static inline double mathlib_fmadd(double x, double y, double z)
{
	if (__builtin_expect(mathlib_fma_way == MATHLIB_FMA_FMA3, 1)) {
		__asm__ __volatile__ ("vfmadd231sd %2, %1, %0" : "+x" (z) : "x" (x), "x" (y));
		return z;
	}
	if (mathlib_fma_way == MATHLIB_FMA_LIBM)
		return fma(x, y, z);
	double p = x * y;
	__asm__ ("" : "+x" (p));	// Never fused, whatever the build's -march
	return p + z;
}
static inline double mathlib_fmsub(double x, double y, double z)
{
	if (__builtin_expect(mathlib_fma_way == MATHLIB_FMA_FMA3, 1)) {
		__asm__ __volatile__ ("vfmsub231sd %2, %1, %0" : "+x" (z) : "x" (x), "x" (y));
		return z;
	}
	if (mathlib_fma_way == MATHLIB_FMA_LIBM)
		return fma(x, y, -z);	// The negation is exact
	double p = x * y;
	__asm__ ("" : "+x" (p));
	return p - z;
}
#define mathlib_fmadd(x, y, z) (mathlib_fmadd)(x, y, z)
#define mathlib_fmsub(x, y, z) (mathlib_fmsub)(x, y, z)
#endif

#endif /* MATHLIB_X86_64_H */
