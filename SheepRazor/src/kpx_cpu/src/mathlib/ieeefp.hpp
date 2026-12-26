/*
 *  ieeefp.hpp - IEEE754 Floating-Point Math library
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

#ifndef IEEEFP_H
#define IEEEFP_H

// Can we use C99 extensions in C++ mode?
#ifdef HAVE_FENV_H
#if defined __GNUC__
#define USE_FENV_H 1
#endif
#endif

// Arch-dependent definitions
#if defined(__i386__)
#include "mathlib/ieeefp-i386.hpp"
#endif
#if defined(__mips__) || (defined(sgi) && defined(mips))
#include "mathlib/ieeefp-mips.hpp"
#endif

#ifdef USE_FENV_H
#include <fenv.h>
#else

// Rounding control
extern "C" int fegetround(void);
extern "C" int fesetround(int);

// Exception flags (the interpreter's FPSCR status bits read them)
extern "C" int fetestexcept(int);
extern "C" int feclearexcept(int);
extern "C" int feraiseexcept(int);

#endif /* FENV_H */

// Make sure previous instructions are executed first
// XXX this is most really a hint to the compiler so that is doesn't
// reorder calls to fe*() functions before the actual computation...
#if defined __GNUC__
#define febarrier() __asm__ __volatile__ ("")
#endif
#ifndef febarrier
#define febarrier()
#endif

/*
 *  The host's exception flags and rounding mode, as the FPSCR's status
 *  bits use them (ppc-execute.cpp): fetestexcept, feclearexcept,
 *  feraiseexcept, fegetround and fesetround under names of their own,
 *  with the same arguments and results.
 *
 *  MinGW-w64's go through one routine that reads the x87 state and MXCSR,
 *  translates their bits, and stores and loads the whole x87 environment
 *  (fnstenv, fldenv) to change a flag: about 100 ns a call, which was a
 *  third of the emulation thread's time under a program that makes many
 *  short calls into the emulator (the Quake III demo's OpenGL calls: each
 *  brings the FPSCR up to date first). On x86-64 the compiler's arithmetic
 *  is SSE's, so MXCSR is read and written here directly. The x87 status
 *  word is still read, and a flag found raised there is cleared by the
 *  library's routine; the rounding mode is set in both, as the library
 *  sets it.
 */
#if defined(__MINGW32__) && defined(__x86_64__)
#define HOST_FENV_MXCSR 1
#include <fenv.h>	/* The FE_ values, whether or not configure found the header */

// The FE_ values are Microsoft's (_SW_INEXACT and so on); MXCSR and the
// x87 status word have invalid, denormal, zero divide, overflow,
// underflow and inexact in bits 0 to 5
static inline unsigned host_fe_to_bits(int excepts)
{
	return ((excepts & FE_INVALID) ? 0x01 : 0) | ((excepts & FE_DIVBYZERO) ? 0x04 : 0) |
		((excepts & FE_OVERFLOW) ? 0x08 : 0) | ((excepts & FE_UNDERFLOW) ? 0x10 : 0) |
		((excepts & FE_INEXACT) ? 0x20 : 0);
}

static inline int host_fe_from_bits(unsigned bits)
{
	return ((bits & 0x01) ? FE_INVALID : 0) | ((bits & 0x04) ? FE_DIVBYZERO : 0) |
		((bits & 0x08) ? FE_OVERFLOW : 0) | ((bits & 0x10) ? FE_UNDERFLOW : 0) |
		((bits & 0x20) ? FE_INEXACT : 0);
}

static inline int host_fetestexcept(int excepts)
{
	unsigned mxcsr;
	unsigned short sw;
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	__asm__ __volatile__("fnstsw %0" : "=m" (sw));
	return host_fe_from_bits((mxcsr | sw) & host_fe_to_bits(excepts));
}

static inline int host_feclearexcept(int excepts)
{
	const unsigned bits = host_fe_to_bits(excepts);
	unsigned mxcsr;
	unsigned short sw;
	__asm__ __volatile__("fnstsw %0" : "=m" (sw));
	if (sw & bits)
		return feclearexcept(excepts);
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	if (mxcsr & bits) {
		mxcsr &= ~bits;
		__asm__ __volatile__("ldmxcsr %0" : : "m" (mxcsr));
	}
	return 0;
}

// A flag raised in MXCSR reads as one raised in the x87 status word does,
// here and in the library's fetestexcept; no exception is unmasked
static inline int host_feraiseexcept(int excepts)
{
	const unsigned bits = host_fe_to_bits(excepts);
	unsigned mxcsr;
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	if (~mxcsr & bits) {
		mxcsr |= bits;
		__asm__ __volatile__("ldmxcsr %0" : : "m" (mxcsr));
	}
	return 0;
}

// MXCSR has the rounding mode in bits 13 and 14, the x87 control word in
// bits 10 and 11, and the FE_ values (_RC_DOWN and so on) in bits 8 and 9:
// nearest, down, up and toward zero in all three
static inline int host_fegetround(void)
{
	unsigned mxcsr;
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	return (mxcsr >> 5) & 0x300;
}

static inline int host_fesetround(int round)
{
	if (round & ~0x300)
		return 1;
	unsigned mxcsr;
	unsigned short cw;
	__asm__ __volatile__("stmxcsr %0" : "=m" (mxcsr));
	if (((mxcsr >> 5) & 0x300) != (unsigned)round) {
		mxcsr = (mxcsr & ~0x6000) | (round << 5);
		__asm__ __volatile__("ldmxcsr %0" : : "m" (mxcsr));
	}
	__asm__ __volatile__("fnstcw %0" : "=m" (cw));
	if (((cw >> 2) & 0x300) != round) {
		cw = (cw & ~0xc00) | (round << 2);
		__asm__ __volatile__("fldcw %0" : : "m" (cw));
	}
	return 0;
}
#elif defined(__aarch64__) && defined(__GNUC__) && (defined(__APPLE__) || defined(__linux__))
#define HOST_FENV_FPSR 1
#include <fenv.h>
#if FE_INVALID != 0x01 || FE_DIVBYZERO != 0x02 || FE_OVERFLOW != 0x04 || FE_UNDERFLOW != 0x08 || FE_INEXACT != 0x10
#error "The FE_ values are not FPSR's flag bits here"
#endif

/*
 *  On AArch64 macOS and Linux the FE_ values are FPSR's cumulative flag
 *  bits (checked above). Each read or write of FPSR waits for the
 *  floating point in flight, and macOS's feclearexcept writes FPSR back
 *  whether a flag was raised or not. On Apple silicon, the library's two
 *  calls around each call into the emulator (execute_native_op) took more
 *  than half of the emulation thread's time in a run of short OpenGL
 *  calls. Here the calls are inline, FPSR is read once in each, and it is
 *  written only when a flag to clear is raised.
 */
static inline int host_fetestexcept(int excepts)
{
	unsigned long long fpsr;
	__asm__ __volatile__("mrs %0, fpsr" : "=r" (fpsr) : : "memory");
	return (int)(fpsr & (unsigned)(excepts & FE_ALL_EXCEPT));
}

static inline int host_feclearexcept(int excepts)
{
	const unsigned long long bits = (unsigned)(excepts & FE_ALL_EXCEPT);
	unsigned long long fpsr;
	__asm__ __volatile__("mrs %0, fpsr" : "=r" (fpsr) : : "memory");
	if (fpsr & bits)
		__asm__ __volatile__("msr fpsr, %0" : : "r" (fpsr & ~bits) : "memory");
	return 0;
}

static inline int host_feraiseexcept(int excepts) { return feraiseexcept(excepts); }
static inline int host_fegetround(void) { return fegetround(); }
static inline int host_fesetround(int round) { return fesetround(round); }
#else
static inline int host_fetestexcept(int excepts) { return fetestexcept(excepts); }
static inline int host_feclearexcept(int excepts) { return feclearexcept(excepts); }
static inline int host_feraiseexcept(int excepts) { return feraiseexcept(excepts); }
static inline int host_fegetround(void) { return fegetround(); }
static inline int host_fesetround(int round) { return fesetround(round); }
#endif

// HOST_FLOAT_WORDS_BIG_ENDIAN is a tristate:
//   yes (1) / no (0) / default (undefined)
#if HOST_FLOAT_WORDS_BIG_ENDIAN
#define FLOAT_WORD_ORDER_BIG_ENDIAN
#elif defined(WORDS_BIGENDIAN)
#define FLOAT_WORD_ORDER_BIG_ENDIAN
#endif

// Representation of an IEEE 754 float
union mathlib_ieee_float_shape_type {
	float value;
	uint32 word;
};

#define MATHLIB_GET_FLOAT_WORD(i,d)				\
do {											\
	mathlib_ieee_float_shape_type gf_u;			\
	gf_u.value = (d);							\
	(i) = gf_u.word;							\
} while (0)

#define MATHLIB_SET_FLOAT_WORD(d,i)				\
do {											\
	mathlib_ieee_float_shape_type sf_u;			\
	sf_u.word = (i);							\
	(d) = sf_u.value;							\
} while (0)

// Representation of an IEEE 754 double
union mathlib_ieee_double_shape_type {
	double value;
	struct {
#ifdef FLOAT_WORD_ORDER_BIG_ENDIAN
		uint32 msw;
		uint32 lsw;
#else
		uint32 lsw;
		uint32 msw;
#endif
	} parts;
};

#define MATHLIB_EXTRACT_WORDS(ix0,ix1,d)		\
do {											\
	mathlib_ieee_double_shape_type ew_u;		\
	ew_u.value = (d);							\
	(ix0) = ew_u.parts.msw;						\
	(ix1) = ew_u.parts.lsw;						\
} while (0)

#define MATHLIB_GET_HIGH_WORD(i,d)				\
do {											\
	mathlib_ieee_double_shape_type gh_u;		\
	gh_u.value = (d);							\
	(i) = gh_u.parts.msw;						\
} while (0)

#define MATHLIB_GET_LOW_WORD(i,d)				\
do {											\
	mathlib_ieee_double_shape_type gl_u;		\
	gl_u.value = (d);							\
	(i) = gl_u.parts.lsw;						\
} while (0)

#endif /* IEEEFP_H */
