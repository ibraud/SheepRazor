/*
 *  ppc-altivec-fp.hpp - AltiVec floating-point instructions, lane by lane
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
 *  The interpreter (ppc-execute.cpp) and the AArch64 JIT's helper
 *  (sheepshaver_glue.cpp) both compute these instructions here, so that
 *  they agree. The rules follow the AltiVec Technology Programming
 *  Environments Manual (Rev. 3), cited by section and page:
 *
 *  - VSCR[NJ] = 1 (3.2.1.2, p. 3-11): a denormal source counts as a zero
 *    of its own sign, and a denormal result is replaced by a zero of its
 *    sign. The manual detects underflow before rounding (3.2.4.6, p. 3-14);
 *    here a result is flushed after rounding, so a tiny result that rounds
 *    up to the smallest normal number stays normal (see PLAN.md).
 *  - NaN sources (3.2.4.1, p. 3-12; 3.2.5.1 and 3.2.5.2, p. 3-15): the
 *    result is the first NaN of vA, vB and vC, in that order, with an SNaN
 *    made quiet. It is never negated.
 *  - Invalid operations (3.2.4.2, p. 3-13; 3.2.5.5, p. 3-15) give the
 *    positive quiet NaN 0x7FC00000, whatever NaN the host would make.
 *  - A floating-point compare with a NaN is false; vcmpbfp gives
 *    0xC0000000 for it (3.2.4.1, p. 3-13).
 *  - vrfin rounds to the nearest integer, ties to even (Table 6-2, p. 6-4).
 *  - The arithmetic rounds to nearest, ties to even, whatever FPSCR[RN]
 *    says (3.2.3, p. 3-12), and so do vcfsx and vcfux (pp. 6-49, 6-50).
 *    The host's rounding mode follows RN, for the scalar instructions; so
 *    compute() puts it to nearest while it runs an operation that rounds,
 *    when it is not already, and to_float() rounds in integers. vrfiz,
 *    vrfip and vrfim round by their own definition (pp. 6-126 to 6-128),
 *    as vctsxs and vctuxs do (toward zero, pp. 6-65, 6-66); the compares,
 *    vmaxfp and vminfp do not round.
 */

#ifndef PPC_ALTIVEC_FP_H
#define PPC_ALTIVEC_FP_H

#include <stdint.h>
#include <string.h>
#include <math.h>
#include "mathlib/ieeefp.hpp"	/* fegetround and fesetround, on every host */
#ifdef __MINGW64__
#include <fenv.h>	/* ieeefp.hpp only declares the functions there: FE_TONEAREST */
#endif
#if defined(__SSE2__)
#include <emmintrin.h>	/* out here: inside the namespace its names would be altivec_fp's */
#endif

namespace altivec_fp {

enum {
	VADDFP, VSUBFP, VMAXFP, VMINFP, VMADDFP, VNMSUBFP,
	VREFP, VRSQRTEFP, VEXPTEFP, VLOGEFP,
	VRFIN, VRFIZ, VRFIP, VRFIM,
	VCMPEQFP, VCMPGEFP, VCMPGTFP, VCMPBFP,
	NONE
};

static const uint32_t SIGN = 0x80000000;
static const uint32_t QUIET = 0x00400000;
static const uint32_t DEFAULT_NAN = 0x7fc00000;

static inline float to_f(uint32_t x) { float f; memcpy(&f, &x, sizeof f); return f; }
static inline uint32_t to_u(float f) { uint32_t x; memcpy(&x, &f, sizeof x); return x; }
static inline bool is_nan(uint32_t x) { return (x & 0x7fffffff) > 0x7f800000; }
static inline bool is_denormal(uint32_t x) { return (x & 0x7f800000) == 0 && (x & 0x007fffff) != 0; }

/* Under NJ, a denormal becomes a zero of its sign. */
static inline uint32_t flush(uint32_t x, bool nj)
{
	return (nj && is_denormal(x)) ? (x & SIGN) : x;
}

/* The result of an operation whose sources were all numbers: a NaN can
 * only come from an invalid operation. */
static inline uint32_t result(uint32_t x, bool nj)
{
	return is_nan(x) ? DEFAULT_NAN : flush(x, nj);
}

/* The first NaN of the sources, quieted. */
static inline bool first_nan(uint32_t &r, uint32_t a, uint32_t b)
{
	if (is_nan(a)) { r = a | QUIET; return true; }
	if (is_nan(b)) { r = b | QUIET; return true; }
	return false;
}

static inline bool first_nan(uint32_t &r, uint32_t a, uint32_t b, uint32_t c)
{
	if (first_nan(r, a, b))
		return true;
	if (is_nan(c)) { r = c | QUIET; return true; }
	return false;
}

/* Round to the nearest integer, ties to even, in any host rounding mode. */
static inline uint32_t round_nearest_even(uint32_t x)
{
	const uint32_t e = (x >> 23) & 0xff;
	if (e >= 150)				/* an integer already, an infinity or a NaN */
		return x;
	if (e < 126)				/* below 0.5 in magnitude */
		return x & SIGN;
	const float f = to_f(x);
	const float lo = floorf(f);
	const float frac = f - lo;	/* exact */
	float r = lo;
	if (frac > 0.5f || (frac == 0.5f && ((int32_t)lo & 1)))
		r = lo + 1.0f;
	return r == 0.0f ? (x & SIGN) : to_u(r);
}

/* x * y + z with one rounding, as vmaddfp and vnmsubfp need. fmaf is
 * the C library's; a MinGW program linked with msvcrt.dll (MSYS2's
 * MINGW64 and MINGW32) finds none there and gets libmingwex's own, which
 * is not correctly rounded (the instruction tests found it one ulp off,
 * on 2026-12-18). There the sum is worked out in double: the product of
 * two floats is exact in a double, and the sum is exact up to an error
 * that is itself exact. Rounding that sum to a float gives the right
 * result unless the sum lies exactly on a float midpoint; then the sign
 * of the error decides, and zero error leaves the tie to the rounding to
 * nearest even. Anything else (non-finite, overflow, a zero sum) goes to
 * fmaf. A link with the UCRT (the cross compilers', MSYS2's UCRT64) calls
 * the UCRT's fmaf, which rounds once. */
static inline float fused_madd(float x, float y, float z)
{
#if defined(__MINGW32__) && !defined(_UCRT)
	const double p = (double)x * (double)y;		/* exact */
	const double zd = (double)z;
	const double s = p + zd;
	if (!(fabs(s) < 3.4028234663852886e38) || s == 0.0)	/* FLT_MAX; NaN too */
		return fmaf(x, y, z);
	const double bb = s - p;
	const double err = (p - (s - bb)) + (zd - bb);	/* p + zd == s + err */
	const float r = (float)s;
	if (err == 0.0)
		return r;
	const double d = s - (double)r;			/* exact */
	const float up = nextafterf(r, HUGE_VALF), down = nextafterf(r, -HUGE_VALF);
	const double gap = d > 0 ? (double)up - (double)r : (double)r - (double)down;
	if (fabs(d) != 0.5 * gap)
		return r;				/* not a midpoint: the rounding is right */
	const float other = d > 0 ? up : down;
	if (err > 0)
		return r > other ? r : other;
	return r < other ? r : other;
#else
	return fmaf(x, y, z);
#endif
}

#if defined(__GNUC__)
#define ALTIVEC_FP_NOINLINE __attribute__((noinline))
#define ALTIVEC_FP_INLINE __attribute__((always_inline))
#else
#define ALTIVEC_FP_NOINLINE
#define ALTIVEC_FP_INLINE
#endif

/* vrfiz, vrfip and vrfim: a zero result has the operand's sign (it comes
 * from an operand of magnitude under 1, or from a zero). The compiler may
 * work truncf, ceilf and floorf out with a subtraction, which gives -0 for
 * +0 - +0 when the host rounds toward minus infinity (GCC on x86-64
 * without SSE4.1: floorf(+0) and floorf(0.5) were -0 under RN 3). */
static inline uint32_t zero_signed_as(uint32_t r, uint32_t operand)
{
	return (r & ~SIGN) == 0 ? (operand & SIGN) : r;
}

/* One lane. vD = vA op vB for the two-source forms, vA * vC + vB for
 * vmaddfp, -(vA * vC - vB) for vnmsubfp, and op(vB) for the one-source
 * forms. It and lanes are inlined in each caller: a call costs about as
 * much as the arithmetic. */
static inline ALTIVEC_FP_INLINE uint32_t lane(int kind, uint32_t a, uint32_t b, uint32_t c, bool nj)
{
	uint32_t n;
	switch (kind) {
	case VADDFP:
	case VSUBFP:
	{
		if (first_nan(n, a, b))
			return n;
		const float x = to_f(flush(a, nj)), y = to_f(flush(b, nj));
		return result(to_u(kind == VADDFP ? x + y : x - y), nj);
	}
	case VMAXFP:
	case VMINFP:
	{
		if (first_nan(n, a, b))
			return n;
		a = flush(a, nj);
		b = flush(b, nj);
		if (((a | b) & ~SIGN) == 0)	/* two zeros: +0 is the greater */
			return kind == VMAXFP ? (a & b) : (a | b);
		const float x = to_f(a), y = to_f(b);
		return (kind == VMAXFP ? x > y : x < y) ? a : b;
	}
	case VMADDFP:
	{
		if (first_nan(n, a, b, c))
			return n;
		const float r = fused_madd(to_f(flush(a, nj)), to_f(flush(c, nj)), to_f(flush(b, nj)));
		return result(to_u(r), nj);
	}
	case VNMSUBFP:
	{
		if (first_nan(n, a, b, c))
			return n;
		/* The negation of the rounded vA * vC - vB, so that an exact
		 * zero comes out as -0 (4.2.2.3, p. 4-16; vnmsubfp, p. 6-109). */
		const uint32_t t = to_u(fused_madd(to_f(flush(a, nj)), to_f(flush(c, nj)), to_f(flush(b, nj) ^ SIGN)));
		if (is_nan(t))
			return DEFAULT_NAN;
		return flush(t, nj) ^ SIGN;
	}
	case VREFP:
		if (is_nan(b))
			return b | QUIET;
		return result(to_u(1.0f / to_f(flush(b, nj))), nj);
	case VRSQRTEFP:		/* -0 gives -inf, a negative number the default NaN */
		if (is_nan(b))
			return b | QUIET;
		return result(to_u(1.0f / sqrtf(to_f(flush(b, nj)))), nj);
	case VEXPTEFP:
		if (is_nan(b))
			return b | QUIET;
		return result(to_u(exp2f(to_f(flush(b, nj)))), nj);
	case VLOGEFP:		/* +-0 gives -inf, a negative number the default NaN */
		if (is_nan(b))
			return b | QUIET;
		return result(to_u(log2f(to_f(flush(b, nj)))), nj);
	case VRFIN:
		if (is_nan(b))
			return b | QUIET;
		return round_nearest_even(flush(b, nj));
	case VRFIZ:
		if (is_nan(b))
			return b | QUIET;
		b = flush(b, nj);
		return zero_signed_as(to_u(truncf(to_f(b))), b);
	case VRFIP:
		if (is_nan(b))
			return b | QUIET;
		b = flush(b, nj);
		return zero_signed_as(to_u(ceilf(to_f(b))), b);
	case VRFIM:
		if (is_nan(b))
			return b | QUIET;
		b = flush(b, nj);
		return zero_signed_as(to_u(floorf(to_f(b))), b);
	case VCMPEQFP:
	case VCMPGEFP:
	case VCMPGTFP:
	{
		if (is_nan(a) || is_nan(b))
			return 0;
		const float x = to_f(flush(a, nj)), y = to_f(flush(b, nj));
		const bool t = kind == VCMPEQFP ? x == y : kind == VCMPGEFP ? x >= y : x > y;
		return t ? 0xffffffff : 0;
	}
	case VCMPBFP:
	{
		if (is_nan(a) || is_nan(b))
			return 0xc0000000;
		const float x = to_f(flush(a, nj)), y = to_f(flush(b, nj));
		return (x <= y ? 0 : 0x80000000) | (x >= -y ? 0 : 0x40000000);
	}
	}
	return 0;
}

/* The instruction's kind, from its opcode (primary opcode 4). */
static inline int kind_of(uint32_t opcode)
{
	if ((opcode >> 26) != 4)
		return NONE;
	switch (opcode & 0x3f) {
	case 46: return VMADDFP;
	case 47: return VNMSUBFP;
	}
	switch (opcode & 0x7ff) {
	case 10:   return VADDFP;
	case 74:   return VSUBFP;
	case 1034: return VMAXFP;
	case 1098: return VMINFP;
	case 266:  return VREFP;
	case 330:  return VRSQRTEFP;
	case 394:  return VEXPTEFP;
	case 458:  return VLOGEFP;
	case 522:  return VRFIN;
	case 586:  return VRFIZ;
	case 650:  return VRFIP;
	case 714:  return VRFIM;
	}
	switch (opcode & 0x3ff) {	/* the compares; 0x400 is Rc */
	case 198: return VCMPEQFP;
	case 454: return VCMPGEFP;
	case 710: return VCMPGTFP;
	case 966: return VCMPBFP;
	}
	return NONE;
}

static inline bool is_compare(int kind)
{
	return kind >= VCMPEQFP && kind <= VCMPBFP;
}

/* Whether the kind's result is rounded, by the host's rounding mode */
static inline bool rounds(int kind)
{
	return kind <= VLOGEFP && kind != VMAXFP && kind != VMINFP;
}

/* All four lanes. d may be any of the sources. */
static inline ALTIVEC_FP_INLINE void lanes(int kind, const uint32_t *a, const uint32_t *b,
										   const uint32_t *c, uint32_t *d, bool nj)
{
	uint32_t r[4];
	for (int i = 0; i < 4; i++)
		r[i] = lane(kind, a[i], b[i], c[i], nj);
	for (int i = 0; i < 4; i++)
		d[i] = r[i];
}

/* Whether the host rounds to nearest. On AArch64, from FPCR[RMode]
 * (bits 23:22, 0 for nearest) without a call; elsewhere, fegetround. */
static inline bool host_rounds_to_nearest(void)
{
#if defined(__aarch64__) && defined(__GNUC__)
	uint64_t fpcr;
	__asm__ __volatile__("mrs %0, fpcr" : "=r" (fpcr));
	return (fpcr & (3u << 22)) == 0;
#else
	return fegetround() == FE_TONEAREST;
#endif
}

/* The lanes in round to nearest, then the host's mode back. Neither
 * function is inlined, so that the compiler cannot move the arithmetic
 * across the changes of mode. */
static inline ALTIVEC_FP_NOINLINE void lanes_noinline(int kind, const uint32_t *a, const uint32_t *b,
													   const uint32_t *c, uint32_t *d, bool nj)
{
	lanes(kind, a, b, c, d, nj);
}

static inline ALTIVEC_FP_NOINLINE void lanes_to_nearest(int kind, const uint32_t *a, const uint32_t *b,
														 const uint32_t *c, uint32_t *d, bool nj)
{
	const int mode = fegetround();
	fesetround(FE_TONEAREST);
	lanes_noinline(kind, a, b, c, d, nj);
	fesetround(mode);
}

#if defined(__SSE2__)
#define ALTIVEC_FP_SSE2 1

/* The same lanes four at a time with SSE2, for the kinds it does exactly
 * as lane() does. The NaN rules and VSCR[NJ] are masks on the lanes:
 * SSE's default NaN is 0xFFC00000, not 0x7FC00000, and MXCSR's
 * flush-to-zero is not NJ. vmaddfp, vnmsubfp and the estimates stay in
 * lane(), which computes them with fmaf and the exact divide and root. */
static inline __m128i sse_vi(uint32_t x) { return _mm_set1_epi32((int)x); }
static inline __m128i sse_sel(__m128i m, __m128i a, __m128i b)
{
	return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
}
static inline __m128i sse_isnan(__m128i x)
{
	return _mm_cmpgt_epi32(_mm_and_si128(x, sse_vi(0x7fffffff)), sse_vi(0x7f800000));
}
/* A denormal lane becomes a zero of its sign, as flush() does */
static inline __m128i sse_flush(__m128i x)
{
	const __m128i mant = sse_vi(0x7fffffff);
	const __m128i t = _mm_and_si128(x, mant);
	const __m128i den = _mm_and_si128(_mm_cmpgt_epi32(t, _mm_setzero_si128()),
									  _mm_cmplt_epi32(t, sse_vi(0x00800000)));
	return _mm_andnot_si128(_mm_and_si128(den, mant), x);
}
static inline __m128i sse_load(const uint32_t *p)
{
	return _mm_loadu_si128((const __m128i *)p);
}
/* The first NaN of a and b, quieted, where there is one (first_nan) */
static inline __m128i sse_nan_sources(__m128i a, __m128i b, __m128i r)
{
	r = sse_sel(sse_isnan(b), _mm_or_si128(b, sse_vi(QUIET)), r);
	return sse_sel(sse_isnan(a), _mm_or_si128(a, sse_vi(QUIET)), r);
}
/* result(): the arithmetic's result r from flushed sources, with the
 * default NaN for an invalid operation, then VSCR[NJ] on the result */
static inline __m128i sse_result(__m128i a, __m128i b, __m128i r, bool nj)
{
	r = sse_sel(sse_isnan(r), sse_vi(DEFAULT_NAN), r);
	r = sse_nan_sources(a, b, r);
	return nj ? sse_flush(r) : r;
}

static inline bool sse_kind(int kind)
{
	return kind == VADDFP || kind == VSUBFP;
}

/* Four lanes of a kind sse_kind() accepts. The caller has checked that
 * MXCSR rounds to nearest where the kind adds (vaddfp and vsubfp). */
static inline ALTIVEC_FP_INLINE void sse_lanes(int kind, const uint32_t *a, const uint32_t *b,
											   uint32_t *d, bool nj)
{
	const __m128i va = sse_load(a), vb = sse_load(b);
	const __m128i fa = nj ? sse_flush(va) : va, fb = nj ? sse_flush(vb) : vb;
	const __m128 x = _mm_castsi128_ps(fa), y = _mm_castsi128_ps(fb);
	__m128i r;
	switch (kind) {
	case VADDFP:
		r = sse_result(va, vb, _mm_castps_si128(_mm_add_ps(x, y)), nj);
		break;
	case VSUBFP:
		r = sse_result(va, vb, _mm_castps_si128(_mm_sub_ps(x, y)), nj);
		break;
	}
	_mm_storeu_si128((__m128i *)d, r);
}
#endif

/* The instruction: rounded to nearest in any host mode. With the host in
 * round to nearest, the usual case, this costs one read of the mode an
 * instruction. */
static inline void compute(int kind, const uint32_t *a, const uint32_t *b, const uint32_t *c,
						   uint32_t *d, bool nj)
{
#if defined(ALTIVEC_FP_SSE2)
	if (sse_kind(kind) && (kind != VADDFP && kind != VSUBFP || (_mm_getcsr() & 0x6000) == 0)) {
		sse_lanes(kind, a, b, d, nj);
		return;
	}
#endif
	if (rounds(kind) && !host_rounds_to_nearest())
		lanes_to_nearest(kind, a, b, c, d, nj);
	else
		lanes(kind, a, b, c, d, nj);
}

/* vcfsx and vcfux: v / 2^uimm, rounded to nearest, ties to even, in any
 * host mode (pp. 6-49, 6-50). v is rounded to 24 significant bits here,
 * in integers; its conversion is then exact, and so is the division by a
 * power of two, whose result is never a denormal. */
static inline float to_float(int64_t v, uint32_t uimm)
{
	const bool neg = v < 0;
	uint64_t m = neg ? 0 - (uint64_t)v : (uint64_t)v;
	int s = 0;
	while ((m >> s) >= (1u << 24))
		s++;
	if (s) {
		const uint64_t q = m >> s, rest = m & ((1ull << s) - 1), half = 1ull << (s - 1);
		m = (q + (rest > half || (rest == half && (q & 1)))) << s;
	}
	const float f = (float)m / (float)(1u << uimm);
	return neg ? -f : f;
}

} // namespace altivec_fp

#endif /* PPC_ALTIVEC_FP_H */
