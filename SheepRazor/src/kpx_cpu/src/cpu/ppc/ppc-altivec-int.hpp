/*
 *  ppc-altivec-int.hpp - AltiVec integer add, subtract, logic and compare, by SSE2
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
 *  Each routine takes the bytes of three registers and writes d. These
 *  are lane-wise and non-saturating, so element i of d depends only on
 *  element i of a and b. The registers' elements are laid out in host
 *  lanes in the same way for every operand (ppc-operands.hpp: the
 *  integer operands use ev_direct), so the lanes are the elements and
 *  need no remap. Compares give all ones or all zeros per element, as
 *  the scalar loop does; CR6 is recorded from d by the caller. Where SSE2
 *  is not available (32-bit x86 without -msse2, and other hosts) the
 *  scalar loop in ppc-execute.cpp does the work.
 */

#ifndef PPC_ALTIVEC_INT_HPP
#define PPC_ALTIVEC_INT_HPP

#include "sysdeps.h"

#if defined(__SSE2__)
#include <emmintrin.h>
#define PPC_ALTIVEC_INT_SSE2 1
#else
#define PPC_ALTIVEC_INT_SSE2 0
#endif

namespace altivec_int {

#if PPC_ALTIVEC_INT_SSE2

static inline __m128i ld(const uint8 *p) { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p)); }
static inline void st(uint8 *p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i *>(p), v); }

// NAME(d, a, b): d = EXPR of a and b, where va and vb are the two sources
#define INT_SSE2_FN(NAME, EXPR)								\
static inline void NAME(uint8 *d, const uint8 *a, const uint8 *b)	\
{															\
	const __m128i va = ld(a), vb = ld(b);					\
	st(d, (EXPR));											\
}

INT_SSE2_FN(add_b, _mm_add_epi8(va, vb))
INT_SSE2_FN(add_h, _mm_add_epi16(va, vb))
INT_SSE2_FN(add_w, _mm_add_epi32(va, vb))
INT_SSE2_FN(sub_b, _mm_sub_epi8(va, vb))
INT_SSE2_FN(sub_h, _mm_sub_epi16(va, vb))
INT_SSE2_FN(sub_w, _mm_sub_epi32(va, vb))
INT_SSE2_FN(and_v, _mm_and_si128(va, vb))
INT_SSE2_FN(or_v, _mm_or_si128(va, vb))
INT_SSE2_FN(xor_v, _mm_xor_si128(va, vb))
INT_SSE2_FN(nor_v, _mm_xor_si128(_mm_or_si128(va, vb), _mm_set1_epi32(-1)))
INT_SSE2_FN(cmpeq_b, _mm_cmpeq_epi8(va, vb))
INT_SSE2_FN(cmpeq_h, _mm_cmpeq_epi16(va, vb))
INT_SSE2_FN(cmpeq_w, _mm_cmpeq_epi32(va, vb))
INT_SSE2_FN(cmpgt_sb, _mm_cmpgt_epi8(va, vb))
INT_SSE2_FN(cmpgt_sh, _mm_cmpgt_epi16(va, vb))
INT_SSE2_FN(cmpgt_sw, _mm_cmpgt_epi32(va, vb))
// Unsigned: SSE2 compares signed, so flip each lane's sign bit first
INT_SSE2_FN(cmpgt_ub, _mm_cmpgt_epi8(_mm_xor_si128(va, _mm_set1_epi8((char)0x80)), _mm_xor_si128(vb, _mm_set1_epi8((char)0x80))))
INT_SSE2_FN(cmpgt_uh, _mm_cmpgt_epi16(_mm_xor_si128(va, _mm_set1_epi16((short)0x8000)), _mm_xor_si128(vb, _mm_set1_epi16((short)0x8000))))
INT_SSE2_FN(cmpgt_uw, _mm_cmpgt_epi32(_mm_xor_si128(va, _mm_set1_epi32((int)0x80000000u)), _mm_xor_si128(vb, _mm_set1_epi32((int)0x80000000u))))
#undef INT_SSE2_FN

#endif // PPC_ALTIVEC_INT_SSE2

} // namespace altivec_int

#endif // PPC_ALTIVEC_INT_HPP
