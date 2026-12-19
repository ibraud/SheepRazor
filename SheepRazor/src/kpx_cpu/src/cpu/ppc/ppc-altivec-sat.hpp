/*
 *  ppc-altivec-sat.hpp - AltiVec saturating add and subtract, by NEON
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

namespace altivec_sat {

typedef bool (*fn_t)(uint8 *d, const uint8 *a, const uint8 *b);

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

} // namespace altivec_sat

#endif
