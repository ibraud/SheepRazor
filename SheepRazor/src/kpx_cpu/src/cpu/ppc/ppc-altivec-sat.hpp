/*
 *  ppc-altivec-sat.hpp - AltiVec saturating add and subtract, and packs, by NEON or SSE2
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
 *  Each routine takes the three registers' bytes and returns whether any
 *  element saturated (VSCR[SAT]). The element-wise instructions read and
 *  write the host's lanes, which is the same whichever way the register's
 *  elements are mapped to them, provided the three operands share a
 *  mapping: they do. The sum (or difference) that wraps is compared with
 *  the saturated one: they differ exactly when the element saturated. The
 *  scalar loop in ppc-execute.cpp is the fallback where NEON is not.
 */

#ifndef PPC_ALTIVEC_SAT_HPP
#define PPC_ALTIVEC_SAT_HPP

#include "sysdeps.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define PPC_ALTIVEC_SAT_NEON 1
#else
#define PPC_ALTIVEC_SAT_NEON 0
#endif

// SSE2 is the x86-64 baseline; 32-bit builds take it only with -msse2
#if !PPC_ALTIVEC_SAT_NEON && defined(__SSE2__)
#include <emmintrin.h>
#define PPC_ALTIVEC_SAT_SSE2 1
#else
#define PPC_ALTIVEC_SAT_SSE2 0
#endif

#define PPC_ALTIVEC_SAT_SIMD (PPC_ALTIVEC_SAT_NEON || PPC_ALTIVEC_SAT_SSE2)

namespace altivec_sat {

typedef bool (*fn_t)(uint8 *d, const uint8 *a, const uint8 *b);

#if PPC_ALTIVEC_SAT_SSE2
// SSE2 has the saturating 8- and 16-bit forms. The 32-bit ones are worked
// out from the wrapping result: an overflowing lane takes its saturated
// value. Either way the lanes are compared with the wrapping result (below).
static inline bool sse2_store_sat(uint8 *d, __m128i s, __m128i w)
{
	_mm_storeu_si128((__m128i *)d, s);
	return _mm_movemask_epi8(_mm_cmpeq_epi8(s, w)) != 0xffff;
}

#define SAT_SSE2_FN(NAME, QOP, WOP)										\
static bool NAME(uint8 *d, const uint8 *a, const uint8 *b)				\
{																		\
	const __m128i va = _mm_loadu_si128((const __m128i *)a);				\
	const __m128i vb = _mm_loadu_si128((const __m128i *)b);				\
	return sse2_store_sat(d, QOP(va, vb), WOP(va, vb));					\
}

SAT_SSE2_FN(u8_add,  _mm_adds_epu8,  _mm_add_epi8)
SAT_SSE2_FN(s8_add,  _mm_adds_epi8,  _mm_add_epi8)
SAT_SSE2_FN(u16_add, _mm_adds_epu16, _mm_add_epi16)
SAT_SSE2_FN(s16_add, _mm_adds_epi16, _mm_add_epi16)
SAT_SSE2_FN(u8_sub,  _mm_subs_epu8,  _mm_sub_epi8)
SAT_SSE2_FN(s8_sub,  _mm_subs_epi8,  _mm_sub_epi8)
SAT_SSE2_FN(u16_sub, _mm_subs_epu16, _mm_sub_epi16)
SAT_SSE2_FN(s16_sub, _mm_subs_epi16, _mm_sub_epi16)
#undef SAT_SSE2_FN

// Signed 32-bit overflow: the saturated value is 0x7fffffff for a
// non-negative a, 0x80000000 for a negative one; ovf is all ones where it
// overflowed
static inline __m128i sse2_s32_clamp(__m128i a, __m128i s, __m128i ovf)
{
	const __m128i sat = _mm_xor_si128(_mm_srai_epi32(a, 31), _mm_set1_epi32(0x7fffffff));
	return _mm_or_si128(_mm_and_si128(ovf, sat), _mm_andnot_si128(ovf, s));
}

static bool u32_add(uint8 *d, const uint8 *a, const uint8 *b)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a);
	const __m128i vb = _mm_loadu_si128((const __m128i *)b);
	const __m128i flip = _mm_set1_epi32((int)0x80000000u);
	const __m128i s = _mm_add_epi32(va, vb);
	// the sum wrapped: s <u a
	const __m128i ovf = _mm_cmplt_epi32(_mm_xor_si128(s, flip), _mm_xor_si128(va, flip));
	return sse2_store_sat(d, _mm_or_si128(s, ovf), s);
}

static bool s32_add(uint8 *d, const uint8 *a, const uint8 *b)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a);
	const __m128i vb = _mm_loadu_si128((const __m128i *)b);
	const __m128i s = _mm_add_epi32(va, vb);
	// both operands' signs are the same and the sum's is not
	const __m128i ovf = _mm_srai_epi32(_mm_and_si128(_mm_xor_si128(va, s), _mm_xor_si128(vb, s)), 31);
	return sse2_store_sat(d, sse2_s32_clamp(va, s, ovf), s);
}

static bool u32_sub(uint8 *d, const uint8 *a, const uint8 *b)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a);
	const __m128i vb = _mm_loadu_si128((const __m128i *)b);
	const __m128i flip = _mm_set1_epi32((int)0x80000000u);
	const __m128i s = _mm_sub_epi32(va, vb);
	// a <u b: the difference wrapped, and the result is 0
	const __m128i ovf = _mm_cmplt_epi32(_mm_xor_si128(va, flip), _mm_xor_si128(vb, flip));
	return sse2_store_sat(d, _mm_andnot_si128(ovf, s), s);
}

static bool s32_sub(uint8 *d, const uint8 *a, const uint8 *b)
{
	const __m128i va = _mm_loadu_si128((const __m128i *)a);
	const __m128i vb = _mm_loadu_si128((const __m128i *)b);
	const __m128i s = _mm_sub_epi32(va, vb);
	// a and b have different signs, and the difference's is not a's
	const __m128i ovf = _mm_srai_epi32(_mm_and_si128(_mm_xor_si128(va, vb), _mm_xor_si128(va, s)), 31);
	return sse2_store_sat(d, sse2_s32_clamp(va, s, ovf), s);
}
#endif

#if PPC_ALTIVEC_SAT_NEON
// NAME(d, a, b): d = a OP b elementwise with saturation; true if any saturated
#define SAT_NEON_FN(NAME, ELEM, VT, SFX, MSFX, QOP, WOP, FULL)		\
static bool NAME(uint8 *d, const uint8 *a, const uint8 *b)			\
{																	\
	const VT va = vld1q_##SFX(reinterpret_cast<const ELEM *>(a));	\
	const VT vb = vld1q_##SFX(reinterpret_cast<const ELEM *>(b));	\
	const VT s = QOP(va, vb), w = WOP(va, vb);						\
	vst1q_##SFX(reinterpret_cast<ELEM *>(d), s);					\
	return vminvq_##MSFX(vceqq_##SFX(s, w)) != FULL;				\
}

SAT_NEON_FN(u8_add,  uint8_t,  uint8x16_t, u8,  u8,  vqaddq_u8,  vaddq_u8,  0xff)
SAT_NEON_FN(s8_add,  int8_t,   int8x16_t,  s8,  u8,  vqaddq_s8,  vaddq_s8,  0xff)
SAT_NEON_FN(u16_add, uint16_t, uint16x8_t, u16, u16, vqaddq_u16, vaddq_u16, 0xffff)
SAT_NEON_FN(s16_add, int16_t,  int16x8_t,  s16, u16, vqaddq_s16, vaddq_s16, 0xffff)
SAT_NEON_FN(u32_add, uint32_t, uint32x4_t, u32, u32, vqaddq_u32, vaddq_u32, 0xffffffffu)
SAT_NEON_FN(s32_add, int32_t,  int32x4_t,  s32, u32, vqaddq_s32, vaddq_s32, 0xffffffffu)
SAT_NEON_FN(u8_sub,  uint8_t,  uint8x16_t, u8,  u8,  vqsubq_u8,  vsubq_u8,  0xff)
SAT_NEON_FN(s8_sub,  int8_t,   int8x16_t,  s8,  u8,  vqsubq_s8,  vsubq_s8,  0xff)
SAT_NEON_FN(u16_sub, uint16_t, uint16x8_t, u16, u16, vqsubq_u16, vsubq_u16, 0xffff)
SAT_NEON_FN(s16_sub, int16_t,  int16x8_t,  s16, u16, vqsubq_s16, vsubq_s16, 0xffff)
SAT_NEON_FN(u32_sub, uint32_t, uint32x4_t, u32, u32, vqsubq_u32, vsubq_u32, 0xffffffffu)
SAT_NEON_FN(s32_sub, int32_t,  int32x4_t,  s32, u32, vqsubq_s32, vsubq_s32, 0xffffffffu)
#undef SAT_NEON_FN
#define SAT_FN(NAME) NAME
#else
#define SAT_FN(NAME) NULL
#endif

/*
 *	Packs. The narrowed lanes come out of NEON in host order, with the
 *	result of vA's elements in the low 8 bytes and vB's in the high 8. The
 *	caller's perm (16 bytes) puts each byte where the register's mapping
 *	wants it: a lane is one element, so the permutation is the only
 *	mapping the pack needs. Each routine returns whether any element
 *	saturated. The sat test narrows and widens again, and compares.
 */
#if PPC_ALTIVEC_SAT_NEON
#define PK_TAIL(NARROWED)												\
	const uint8x16_t t = vqtbl1q_u8(NARROWED, vld1q_u8(perm));			\
	vst1q_u8(d, t);

// Halves to bytes: vpkuhum (no saturation)
static bool pk_uh_um(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const uint8x16_t n = vcombine_u8(vmovn_u16(vld1q_u16((const uint16_t *)a)),
									 vmovn_u16(vld1q_u16((const uint16_t *)b)));
	PK_TAIL(n)
	return false;
}


// Halves to bytes, signed to signed (vpkshss)
static bool pk_sh_ss(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const int16x8_t xa = vld1q_s16((const int16_t *)a), xb = vld1q_s16((const int16_t *)b);
	const int8x8_t na = vqmovn_s16(xa), nb = vqmovn_s16(xb);
	const uint16x8_t ea = vceqq_s16(xa, vmovl_s8(na)), eb = vceqq_s16(xb, vmovl_s8(nb));
	const bool sat = vminvq_u16(vandq_u16(ea, eb)) != 0xffff;
	const uint8x16_t n = vreinterpretq_u8_s8(vcombine_s8(na, nb));
	PK_TAIL(n)
	return sat;
}

// Halves to bytes, signed to unsigned (vpkshus)
static bool pk_sh_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const int16x8_t xa = vld1q_s16((const int16_t *)a), xb = vld1q_s16((const int16_t *)b);
	const uint8x8_t na = vqmovun_s16(xa), nb = vqmovun_s16(xb);
	const uint16x8_t ea = vceqq_s16(xa, vreinterpretq_s16_u16(vmovl_u8(na)));
	const uint16x8_t eb = vceqq_s16(xb, vreinterpretq_s16_u16(vmovl_u8(nb)));
	const bool sat = vminvq_u16(vandq_u16(ea, eb)) != 0xffff;
	const uint8x16_t n = vcombine_u8(na, nb);
	PK_TAIL(n)
	return sat;
}

// Halves to bytes, unsigned to unsigned (vpkuhus)
static bool pk_uh_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const uint16x8_t xa = vld1q_u16((const uint16_t *)a), xb = vld1q_u16((const uint16_t *)b);
	const uint8x8_t na = vqmovn_u16(xa), nb = vqmovn_u16(xb);
	const uint16x8_t ea = vceqq_u16(xa, vmovl_u8(na)), eb = vceqq_u16(xb, vmovl_u8(nb));
	const bool sat = vminvq_u16(vandq_u16(ea, eb)) != 0xffff;
	const uint8x16_t n = vcombine_u8(na, nb);
	PK_TAIL(n)
	return sat;
}

// Words to halves: vpkuwum (no saturation)
static bool pk_uw_um(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const uint8x16_t n = vreinterpretq_u8_u16(vcombine_u16(vmovn_u32(vld1q_u32((const uint32_t *)a)),
														   vmovn_u32(vld1q_u32((const uint32_t *)b))));
	PK_TAIL(n)
	return false;
}

// Words to halves, signed to signed (vpkswss)
static bool pk_sw_ss(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const int32x4_t xa = vld1q_s32((const int32_t *)a), xb = vld1q_s32((const int32_t *)b);
	const int16x4_t na = vqmovn_s32(xa), nb = vqmovn_s32(xb);
	const uint32x4_t ea = vceqq_s32(xa, vmovl_s16(na)), eb = vceqq_s32(xb, vmovl_s16(nb));
	const bool sat = vminvq_u32(vandq_u32(ea, eb)) != 0xffffffffu;
	const uint8x16_t n = vreinterpretq_u8_s16(vcombine_s16(na, nb));
	PK_TAIL(n)
	return sat;
}

// Words to halves, signed to unsigned (vpkswus)
static bool pk_sw_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const int32x4_t xa = vld1q_s32((const int32_t *)a), xb = vld1q_s32((const int32_t *)b);
	const uint16x4_t na = vqmovun_s32(xa), nb = vqmovun_s32(xb);
	const uint32x4_t ea = vceqq_s32(xa, vreinterpretq_s32_u32(vmovl_u16(na)));
	const uint32x4_t eb = vceqq_s32(xb, vreinterpretq_s32_u32(vmovl_u16(nb)));
	const bool sat = vminvq_u32(vandq_u32(ea, eb)) != 0xffffffffu;
	const uint8x16_t n = vreinterpretq_u8_u16(vcombine_u16(na, nb));
	PK_TAIL(n)
	return sat;
}

// Words to halves, unsigned to unsigned (vpkuwus)
static bool pk_uw_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *perm)
{
	const uint32x4_t xa = vld1q_u32((const uint32_t *)a), xb = vld1q_u32((const uint32_t *)b);
	const uint16x4_t na = vqmovn_u32(xa), nb = vqmovn_u32(xb);
	const uint32x4_t ea = vceqq_u32(xa, vmovl_u16(na)), eb = vceqq_u32(xb, vmovl_u16(nb));
	const bool sat = vminvq_u32(vandq_u32(ea, eb)) != 0xffffffffu;
	const uint8x16_t n = vreinterpretq_u8_u16(vcombine_u16(na, nb));
	PK_TAIL(n)
	return sat;
}
#undef PK_TAIL
#endif

#if PPC_ALTIVEC_SAT_SSE2
/*
 *	SSE2 packs narrow in host order as NEON does: a's narrowed lanes fill
 *	the low half of the result, b's the high. The bytes then go where the
 *	register's mapping (ev_mixed) puts them: result byte h takes narrowed
 *	byte h ^ 2 (the halves of each word swap), and result half h takes
 *	half h ^ 1. The perm argument is for NEON and is not used here.
 */
static inline __m128i sse2_pk_bytes(__m128i n)
{
	return _mm_or_si128(_mm_slli_epi32(n, 16), _mm_srli_epi32(n, 16));
}

static inline __m128i sse2_pk_halves(__m128i n)
{
	return _mm_shufflehi_epi16(_mm_shufflelo_epi16(n, 0xb1), 0xb1);
}

static inline __m128i sse2_load(const uint8 *p)
{
	return _mm_loadu_si128((const __m128i *)p);
}

// ok_a, ok_b: lanes that did not clip (all ones); true if any clipped
static inline bool sse2_pk_clipped(__m128i ok_a, __m128i ok_b)
{
	return _mm_movemask_epi8(_mm_and_si128(ok_a, ok_b)) != 0xffff;
}

// Halves to bytes, no saturation (vpkuhum)
static bool pk_uh_um(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	const __m128i lo = _mm_set1_epi16(0x00ff);
	const __m128i n = _mm_packus_epi16(_mm_and_si128(sse2_load(a), lo), _mm_and_si128(sse2_load(b), lo));
	_mm_storeu_si128((__m128i *)d, sse2_pk_bytes(n));
	return false;
}

// Halves to bytes, signed to signed (vpkshss): a lane clips when it does
// not survive the sign-extension of its low byte
static bool pk_sh_ss(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	const __m128i xa = sse2_load(a), xb = sse2_load(b);
	const __m128i n = _mm_packs_epi16(xa, xb);
	const __m128i ok_a = _mm_cmpeq_epi16(xa, _mm_srai_epi16(_mm_slli_epi16(xa, 8), 8));
	const __m128i ok_b = _mm_cmpeq_epi16(xb, _mm_srai_epi16(_mm_slli_epi16(xb, 8), 8));
	_mm_storeu_si128((__m128i *)d, sse2_pk_bytes(n));
	return sse2_pk_clipped(ok_a, ok_b);
}

// Halves to bytes, signed to unsigned (vpkshus): negative lanes go to 0,
// lanes over 255 to 255
static inline __m128i sse2_clip_s16_u8(__m128i x, __m128i *ok)
{
	const __m128i nonneg = _mm_andnot_si128(_mm_srai_epi16(x, 15), x);
	const __m128i hi = _mm_cmpgt_epi16(nonneg, _mm_set1_epi16(0x00ff));
	const __m128i res = _mm_or_si128(_mm_andnot_si128(hi, nonneg), _mm_and_si128(hi, _mm_set1_epi16(0x00ff)));
	*ok = _mm_cmpeq_epi16(x, res);
	return res;
}

static bool pk_sh_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	__m128i ok_a, ok_b;
	const __m128i na = sse2_clip_s16_u8(sse2_load(a), &ok_a);
	const __m128i nb = sse2_clip_s16_u8(sse2_load(b), &ok_b);
	_mm_storeu_si128((__m128i *)d, sse2_pk_bytes(_mm_packus_epi16(na, nb)));
	return sse2_pk_clipped(ok_a, ok_b);
}

// Halves to bytes, unsigned to unsigned (vpkuhus): lanes over 255 go to 255
static inline __m128i sse2_clip_u16_u8(__m128i x, __m128i *ok)
{
	const __m128i hi = _mm_cmpgt_epi16(_mm_srli_epi16(x, 8), _mm_setzero_si128());
	const __m128i res = _mm_or_si128(_mm_andnot_si128(hi, x), _mm_and_si128(hi, _mm_set1_epi16(0x00ff)));
	*ok = _mm_cmpeq_epi16(x, res);
	return res;
}

static bool pk_uh_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	__m128i ok_a, ok_b;
	const __m128i na = sse2_clip_u16_u8(sse2_load(a), &ok_a);
	const __m128i nb = sse2_clip_u16_u8(sse2_load(b), &ok_b);
	_mm_storeu_si128((__m128i *)d, sse2_pk_bytes(_mm_packus_epi16(na, nb)));
	return sse2_pk_clipped(ok_a, ok_b);
}

// Words to halves, no saturation (vpkuwum): the low halves, sign-extended
// so that packssdw keeps them whole
static bool pk_uw_um(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	const __m128i xa = sse2_load(a), xb = sse2_load(b);
	const __m128i ta = _mm_srai_epi32(_mm_slli_epi32(xa, 16), 16);
	const __m128i tb = _mm_srai_epi32(_mm_slli_epi32(xb, 16), 16);
	_mm_storeu_si128((__m128i *)d, sse2_pk_halves(_mm_packs_epi32(ta, tb)));
	return false;
}

// Words to halves, signed to signed (vpkswss)
static bool pk_sw_ss(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	const __m128i xa = sse2_load(a), xb = sse2_load(b);
	const __m128i ok_a = _mm_cmpeq_epi32(xa, _mm_srai_epi32(_mm_slli_epi32(xa, 16), 16));
	const __m128i ok_b = _mm_cmpeq_epi32(xb, _mm_srai_epi32(_mm_slli_epi32(xb, 16), 16));
	_mm_storeu_si128((__m128i *)d, sse2_pk_halves(_mm_packs_epi32(xa, xb)));
	return sse2_pk_clipped(ok_a, ok_b);
}

// Words to unsigned halves, of a value clipped to 0..65535 (the clipped
// value is in 32-bit lanes; ok: lanes that did not clip)
static inline __m128i sse2_clip_u32_u16(__m128i x, __m128i *ok)
{
	const __m128i nonneg = _mm_andnot_si128(_mm_srai_epi32(x, 31), x);
	const __m128i hi = _mm_cmpgt_epi32(nonneg, _mm_set1_epi32(0xffff));
	const __m128i res = _mm_or_si128(_mm_andnot_si128(hi, nonneg), _mm_and_si128(hi, _mm_set1_epi32(0xffff)));
	*ok = _mm_cmpeq_epi32(x, res);
	return res;
}

// Packs 0..65535 values (32-bit lanes) into halves: shifted down by 32768
// they fit packssdw, and flipping the top bit back gives the unsigned value
static inline __m128i sse2_pack_u16(__m128i ra, __m128i rb)
{
	const __m128i bias = _mm_set1_epi32(32768);
	const __m128i n = _mm_packs_epi32(_mm_sub_epi32(ra, bias), _mm_sub_epi32(rb, bias));
	return _mm_xor_si128(n, _mm_set1_epi16((short)0x8000));
}

// Words to halves, signed to unsigned (vpkswus)
static bool pk_sw_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	__m128i ok_a, ok_b;
	const __m128i ra = sse2_clip_u32_u16(sse2_load(a), &ok_a);
	const __m128i rb = sse2_clip_u32_u16(sse2_load(b), &ok_b);
	_mm_storeu_si128((__m128i *)d, sse2_pk_halves(sse2_pack_u16(ra, rb)));
	return sse2_pk_clipped(ok_a, ok_b);
}

// Words to unsigned halves, unsigned (vpkuwus): the same clip, from
// unsigned words
static inline __m128i sse2_clip_uw_u16(__m128i x, __m128i *ok)
{
	const __m128i hi = _mm_cmpgt_epi32(_mm_srli_epi32(x, 16), _mm_setzero_si128());
	const __m128i res = _mm_or_si128(_mm_andnot_si128(hi, x), _mm_and_si128(hi, _mm_set1_epi32(0xffff)));
	*ok = _mm_cmpeq_epi32(x, res);
	return res;
}

static bool pk_uw_us(uint8 *d, const uint8 *a, const uint8 *b, const uint8 *)
{
	__m128i ok_a, ok_b;
	const __m128i ra = sse2_clip_uw_u16(sse2_load(a), &ok_a);
	const __m128i rb = sse2_clip_uw_u16(sse2_load(b), &ok_b);
	_mm_storeu_si128((__m128i *)d, sse2_pk_halves(sse2_pack_u16(ra, rb)));
	return sse2_pk_clipped(ok_a, ok_b);
}
#endif

} // namespace altivec_sat

#endif
