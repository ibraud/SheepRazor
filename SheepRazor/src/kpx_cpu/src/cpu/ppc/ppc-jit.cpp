/*
 *  ppc-jit.cpp - PowerPC dynamic translation (mid-level)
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

#if ENABLE_DYNGEN

#include "cpu/jit/dyngen-exec.h"
#include "cpu/ppc/ppc-jit.hpp"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-instructions.hpp"
#include "cpu/ppc/ppc-operands.hpp"
#include "utils/utils-cpuinfo.hpp"
#include "utils/utils-sentinel.hpp"

// Mid-level code generator info
const powerpc_jit::jit_info_t *powerpc_jit::jit_info[PPC_I(MAX)];

// PowerPC JIT initializer
powerpc_jit::powerpc_jit(dyngen_cpu_base cpu)
	: powerpc_dyngen(cpu)
{
}

// An operand that refers to an address relative to the emulated machine
static x86_memory_operand vm_memory_operand(int32 d, int b, int i = X86_NOREG, int s = 1) {
	return x86_memory_operand(d + VMBaseDiff, b, i, s);
}

// Experiment: the SSE word-shift form SS_JIT_VSHIFT chose
enum { VS_NONE, VS_SCALAR, VS_LANE2, VS_LANE41, VS_MUL, VS_MUL41 };
static int jit_vshift_mode = VS_NONE;
// Experiment: vspltb by an unaligned movd that puts the byte first (SS_JIT_VSPLTB=zero2)
static bool jit_vspltb_unaligned = false;

// SSSE3 and SSE4.1 as the JIT sees them. SS_JIT_SSSE3=0 compiles as for
// a CPU without SSSE3 (so without SSE4.1 either), to test that path
static bool jit_has_ssse3(void)
{
	const char *e = getenv("SS_JIT_SSSE3");
	return cpuinfo_check_ssse3() && !(e && strcmp(e, "0") == 0);
}

#if defined(__x86_64__)
static bool jit_has_sse4_1(void)
{
	return jit_has_ssse3() && cpuinfo_check_sse4_1();
}
#endif

bool powerpc_jit::initialize(void)
{
	if (!powerpc_dyngen::initialize())
		return false;

	static bool once = true;

	if (once) {
		once = false;

		// default to no handler
		static const jit_info_t jit_not_available = {
			-1,
			(gen_handler_t)&powerpc_jit::gen_not_available,
		};
		for (int i = 0; i < PPC_I(MAX); i++)
			jit_info[i] = &jit_not_available;

		// generic altivec handlers
		static const jit_info_t gen_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_vector_generic_##GEN_OP, &powerpc_dyngen::gen_op_##DYNGEN_OP }
			DEFINE_OP(VADDFP,	2, vaddfp_VD_V0_V1),
			DEFINE_OP(VSUBFP,	2, vsubfp_VD_V0_V1),
			DEFINE_OP(VMADDFP,	3, vmaddfp_VD_V0_V1_V2),
			DEFINE_OP(VNMSUBFP,	3, vnmsubfp_VD_V0_V1_V2),
			DEFINE_OP(VAND,		2, vand_VD_V0_V1),
			DEFINE_OP(VANDC,	2, vandc_VD_V0_V1),
			DEFINE_OP(VNOR,		2, vnor_VD_V0_V1),
			DEFINE_OP(VOR,		2, vor_VD_V0_V1),
			DEFINE_OP(VXOR,		2, vxor_VD_V0_V1),
			DEFINE_OP(MFVSCR,	1, mfvscr_VD),
			DEFINE_OP(MTVSCR,	1, mtvscr_V0),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_vector_generic_##GEN_OP, }
			DEFINE_OP(LVX,		load),
			DEFINE_OP(LVXL,		load),
			DEFINE_OP(LVEWX,	load_word),
			DEFINE_OP(STVX,		store),
			DEFINE_OP(STVXL,	store),
			DEFINE_OP(STVEWX,	store_word),
#undef DEFINE_OP
		};
		for (int i = 0; i < sizeof(gen_vector) / sizeof(gen_vector[0]); i++)
			jit_info[gen_vector[i].mnemo] = &gen_vector[i];

#if defined(__i386__) || defined(__x86_64__)
		// x86 optimized handlers
		static const jit_info_t x86_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_x86_##GEN_OP, }
			DEFINE_OP(MTVSCR,	mtvscr),
			DEFINE_OP(MFVSCR,	mfvscr),
			DEFINE_OP(LVX,		lvx),
			DEFINE_OP(LVXL,		lvx),
			DEFINE_OP(STVX,		stvx),
			DEFINE_OP(STVXL,	stvx)
#undef DEFINE_OP
		};
		for (int i = 0; i < sizeof(x86_vector) / sizeof(x86_vector[0]); i++)
			jit_info[x86_vector[i].mnemo] = &x86_vector[i];

		// MMX optimized handlers
		static const jit_info_t mmx_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_mmx_arith_##GEN_OP, &powerpc_dyngen::gen_op_mmx_##DYNGEN_OP }
			DEFINE_OP(VADDUBM,	2, vaddubm),
			DEFINE_OP(VADDUHM,	2, vadduhm),
			DEFINE_OP(VADDUWM,	2, vadduwm),
			DEFINE_OP(VAND,		2, vand),
			DEFINE_OP(VANDC,	2, vandc),
			DEFINE_OP(VCMPEQUB,	c, vcmpequb),
			DEFINE_OP(VCMPEQUH,	c, vcmpequh),
			DEFINE_OP(VCMPEQUW,	c, vcmpequw),
			DEFINE_OP(VCMPGTSB,	c, vcmpgtsb),
			DEFINE_OP(VCMPGTSH,	c, vcmpgtsh),
			DEFINE_OP(VCMPGTSW,	c, vcmpgtsw),
			DEFINE_OP(VOR,		2, vor),
			DEFINE_OP(VSUBUBM,	2, vsububm),
			DEFINE_OP(VSUBUHM,	2, vsubuhm),
			DEFINE_OP(VSUBUWM,	2, vsubuwm),
			DEFINE_OP(VXOR,		2, vxor)
#undef DEFINE_OP
		};
		if (cpuinfo_check_mmx()) {
			for (int i = 0; i < sizeof(mmx_vector) / sizeof(mmx_vector[0]); i++)
				jit_info[mmx_vector[i].mnemo] = &mmx_vector[i];
		}

		// SSE optimized handlers
		static const jit_info_t sse_vector[] = {
			// new MMX instructions brought into SSE capable CPUs
#define DEFINE_OP(MNEMO, GEN_OP, DYNGEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_mmx_arith_##GEN_OP, &powerpc_dyngen::gen_op_mmx_##DYNGEN_OP }
			DEFINE_OP(VMAXSH,	2, vmaxsh),
			DEFINE_OP(VMAXUB,	2, vmaxub),
			DEFINE_OP(VMINSH,	2, vminsh),
			DEFINE_OP(VMINUB,	2, vminub),
#undef DEFINE_OP
			// full SSE instructions
#define DEFINE_OP(MNEMO, GEN_OP, TYPE_OP, SSE_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_arith_##GEN_OP, (X86_INSN_SSE_##TYPE_OP << 8) | X86_SSE_##SSE_OP }
			DEFINE_OP(VADDFP,	2, PS,ADD),
			DEFINE_OP(VAND,		2, PS,AND),
			DEFINE_OP(VANDC,	s, PS,ANDN),
			DEFINE_OP(VMAXFP,	2, PS,MAX),
			DEFINE_OP(VMINFP,	2, PS,MIN),
			DEFINE_OP(VOR,		2, PS,OR),
			DEFINE_OP(VSUBFP,	2, PS,SUB),
			DEFINE_OP(VXOR,		2, PS,XOR),
			DEFINE_OP(VMINUB,	2, PI,PMINUB),
			DEFINE_OP(VMAXUB,	2, PI,PMAXUB),
			DEFINE_OP(VMINSH,	2, PI,PMINSW),
			DEFINE_OP(VMAXSH,	2, PI,PMAXSW),
			DEFINE_OP(VAVGUB,	2, PI,PAVGB),
			DEFINE_OP(VAVGUH,	2, PI,PAVGW),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, COND) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_arith_c, X86_SSE_CC_##COND }
			DEFINE_OP(VCMPEQFP,	EQ),
			DEFINE_OP(VCMPGEFP,	GE),
			DEFINE_OP(VCMPGTFP,	GT),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse_##GEN_OP }
			DEFINE_OP(VSEL,		vsel),
			DEFINE_OP(VMADDFP,	vmaddfp),
			DEFINE_OP(VNMSUBFP,	vnmsubfp)
#undef DEFINE_OP
		};

		if (cpuinfo_check_sse()) {
			for (int i = 0; i < sizeof(sse_vector) / sizeof(sse_vector[0]); i++)
				jit_info[sse_vector[i].mnemo] = &sse_vector[i];
		}

		// SSE2 optimized handlers
		static const jit_info_t sse2_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, TYPE_OP, SSE_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse2_arith_##GEN_OP, (X86_INSN_SSE_##TYPE_OP << 8) | X86_SSE_##SSE_OP }
			DEFINE_OP(VADDUBM,	2, PI,PADDB),
			DEFINE_OP(VADDUHM,	2, PI,PADDW),
			DEFINE_OP(VADDUWM,	2, PI,PADDD),
			DEFINE_OP(VSUBUBM,	2, PI,PSUBB),
			DEFINE_OP(VSUBUHM,	2, PI,PSUBW),
			DEFINE_OP(VSUBUWM,	2, PI,PSUBD),
			DEFINE_OP(VAND,		2, PI,PAND),
			DEFINE_OP(VANDC,	s, PI,PANDN),
			DEFINE_OP(VOR,		2, PI,POR),
			DEFINE_OP(VXOR,		2, PI,PXOR),
			DEFINE_OP(VCMPEQUB,	c, PI,PCMPEQB),
			DEFINE_OP(VCMPEQUH,	c, PI,PCMPEQW),
			DEFINE_OP(VCMPEQUW,	c, PI,PCMPEQD),
			DEFINE_OP(VCMPGTSB,	c, PI,PCMPGTB),
			DEFINE_OP(VCMPGTSH,	c, PI,PCMPGTW),
			DEFINE_OP(VCMPGTSW,	c, PI,PCMPGTD),
			DEFINE_OP(VREFP,	2, PS,RCP),
			DEFINE_OP(VRSQRTEFP,2, PS,RSQRT),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_sse2_##GEN_OP, }
			DEFINE_OP(VSEL,		vsel),
			DEFINE_OP(VSLDOI,	vsldoi),
			DEFINE_OP(VSPLTB,	vspltb),
			DEFINE_OP(VSPLTH,	vsplth),
			DEFINE_OP(VSPLTW,	vspltw),
			DEFINE_OP(VSPLTISB,	vspltisb),
			DEFINE_OP(VSPLTISH,	vspltish),
			DEFINE_OP(VSPLTISW,	vspltisw)
#undef DEFINE_OP
		};

		if (cpuinfo_check_sse2()) {
			for (int i = 0; i < sizeof(sse2_vector) / sizeof(sse2_vector[0]); i++)
				jit_info[sse2_vector[i].mnemo] = &sse2_vector[i];
		}

		// SSSE3 optimized handlers
		static const jit_info_t ssse3_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_ssse3_##GEN_OP, }
			DEFINE_OP(LVX,		lvx),
			DEFINE_OP(LVXL,		lvx),
			DEFINE_OP(STVX,		stvx),
			DEFINE_OP(STVXL,	stvx),
			DEFINE_OP(VPERM,	vperm)
#undef DEFINE_OP
		};

		if (jit_has_ssse3()) {
			for (int i = 0; i < sizeof(ssse3_vector) / sizeof(ssse3_vector[0]); i++)
				jit_info[ssse3_vector[i].mnemo] = &ssse3_vector[i];
		}
#endif

#if defined(__x86_64__)
		// AVX2 handlers, chosen at start-up: on by default where the CPU
		// and system have AVX2; SS_JIT_AVX2=0 keeps the SSE ones.
		// Without AVX2, SS_JIT_SCALAR_SHIFTS=1 compiles the word shifts
		// on the integer unit (for comparison)
		static const jit_info_t avx2_vector[] = {
#define DEFINE_OP(MNEMO, GEN_OP, SSE_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_avx2_##GEN_OP, X86_SSE_##SSE_OP }
			DEFINE_OP(VADDUWM,	arith_2, PADDD),
			DEFINE_OP(VAND,		arith_2, PAND),
			DEFINE_OP(VXOR,		arith_2, PXOR),
#undef DEFINE_OP
#define DEFINE_OP(MNEMO, GEN_OP) \
			{ PPC_I(MNEMO), (gen_handler_t)&powerpc_jit::gen_avx2_##GEN_OP, }
			DEFINE_OP(VSEL,		vsel),
			DEFINE_OP(VSPLTB,	vspltb),
			DEFINE_OP(VSPLTH,	vsplth),
			DEFINE_OP(VSPLTW,	vspltw),
			DEFINE_OP(VSLW,		vshift),
			DEFINE_OP(VSRW,		vshift),
			DEFINE_OP(VSRAW,	vshift),
			DEFINE_OP(VRLW,		vrlw)
#undef DEFINE_OP
		};
		static const jit_info_t x86_vshift[] = {
			{ PPC_I(VSLW),	(gen_handler_t)&powerpc_jit::gen_x86_vshift, },
			{ PPC_I(VSRW),	(gen_handler_t)&powerpc_jit::gen_x86_vshift, },
			{ PPC_I(VSRAW),	(gen_handler_t)&powerpc_jit::gen_x86_vshift, },
			{ PPC_I(VRLW),	(gen_handler_t)&powerpc_jit::gen_x86_vshift, }
		};
		// Without AVX2, SS_JIT_SSE_SPLAT=1 splats in the vector unit
		static const jit_info_t sse2_splat[] = {
			{ PPC_I(VSPLTW),	(gen_handler_t)&powerpc_jit::gen_sse2_vspltw_mem, }
		};
		static const jit_info_t ssse3_splat[] = {
			{ PPC_I(VSPLTB),	(gen_handler_t)&powerpc_jit::gen_ssse3_vspltb, },
			{ PPC_I(VSPLTH),	(gen_handler_t)&powerpc_jit::gen_ssse3_vsplth, }
		};

		const char *avx2_env = getenv("SS_JIT_AVX2");
		const char *scalar_env = getenv("SS_JIT_SCALAR_SHIFTS");
		const char *splat_env = getenv("SS_JIT_SSE_SPLAT");
		const bool avx2_cpu = cpuinfo_check_avx2();
		const bool avx2 = avx2_cpu && jit_has_ssse3() && !(avx2_env && strcmp(avx2_env, "0") == 0);
		const bool sse_splat = !avx2 && splat_env && strcmp(splat_env, "1") == 0;
		if (avx2) {
			for (int i = 0; i < sizeof(avx2_vector) / sizeof(avx2_vector[0]); i++)
				jit_info[avx2_vector[i].mnemo] = &avx2_vector[i];
		}
		else if (scalar_env && strcmp(scalar_env, "1") == 0) {
			for (int i = 0; i < sizeof(x86_vshift) / sizeof(x86_vshift[0]); i++)
				jit_info[x86_vshift[i].mnemo] = &x86_vshift[i];
		}
		if (sse_splat) {
			for (int i = 0; i < sizeof(sse2_splat) / sizeof(sse2_splat[0]); i++)
				jit_info[sse2_splat[i].mnemo] = &sse2_splat[i];
			if (jit_has_ssse3()) {
				for (int i = 0; i < sizeof(ssse3_splat) / sizeof(ssse3_splat[0]); i++)
					jit_info[ssse3_splat[i].mnemo] = &ssse3_splat[i];
			}
		}
		fprintf(stderr, "JIT: AVX2 templates %s (%s)%s%s%s\n", avx2 ? "on" : "off",
				!avx2_cpu ? "no AVX2 on this CPU or system" : avx2 ? "the CPU has AVX2" : "SS_JIT_AVX2=0",
				(!avx2 && scalar_env && strcmp(scalar_env, "1") == 0) ? "; word shifts on the integer unit" : "",
				sse_splat ? (jit_has_ssse3() ? "; splats by pshufd and pshufb" : "; vspltw by pshufd") : "",
				!jit_has_ssse3() ? (cpuinfo_check_ssse3() ? "; SSSE3 off (SS_JIT_SSSE3=0)" : "; no SSSE3") :
				!jit_has_sse4_1() ? "; no SSE4.1" : "");

		// Experiment: SSE variants, set one at a time over whatever is above
		static const jit_info_t exp_lane[] = {
			{ PPC_I(VSLW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_lane, },
			{ PPC_I(VSRW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_lane, },
			{ PPC_I(VSRAW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_lane, }
		};
		static const jit_info_t exp_mul[] = {
			{ PPC_I(VSLW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_mul, },
			{ PPC_I(VSRW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_mul, },
			{ PPC_I(VSRAW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_mul, },
			{ PPC_I(VRLW),	(gen_handler_t)&powerpc_jit::gen_sse_vshift_mul, }
		};
		static const jit_info_t exp_splat[] = {
			{ PPC_I(VSPLTH),	(gen_handler_t)&powerpc_jit::gen_ssse3_vsplth, },
			{ PPC_I(VSPLTH),	(gen_handler_t)&powerpc_jit::gen_sse2_vsplth_lw, },
			{ PPC_I(VSPLTB),	(gen_handler_t)&powerpc_jit::gen_ssse3_vspltb, },
			{ PPC_I(VSPLTB),	(gen_handler_t)&powerpc_jit::gen_ssse3_vspltb_zero, }
		};
		// Forms that need SSSE3 or SSE4.1 are refused without it
		const bool ssse3 = jit_has_ssse3(), sse41 = jit_has_sse4_1();
		const char *e;
		if ((e = getenv("SS_JIT_VSHIFT")) != NULL && *e) {
			const jit_info_t *tab = NULL;
			if (strcmp(e, "scalar") == 0)		{ jit_vshift_mode = VS_SCALAR; tab = x86_vshift; }
			else if (strcmp(e, "lane2") == 0)	{ jit_vshift_mode = VS_LANE2; tab = exp_lane; }
			else if (strcmp(e, "lane41") == 0 && sse41)	{ jit_vshift_mode = VS_LANE41; tab = exp_lane; }
			else if (strcmp(e, "mul") == 0)		{ jit_vshift_mode = VS_MUL; tab = exp_mul; }
			else if (strcmp(e, "mul41") == 0 && sse41)	{ jit_vshift_mode = VS_MUL41; tab = exp_mul; }
			else fprintf(stderr, "JIT: experiment VSHIFT=%s refused\n", e);
			if (tab) {
				for (int i = 0; i < 3; i++)
					jit_info[tab[i].mnemo] = &tab[i];
			}
		}
		if ((e = getenv("SS_JIT_VROT")) != NULL && *e) {
			if (strcmp(e, "scalar") == 0)
				jit_info[PPC_I(VRLW)] = &x86_vshift[3];
			else if (strcmp(e, "mul") == 0)
				jit_info[PPC_I(VRLW)] = &exp_mul[3];
		}
		if ((e = getenv("SS_JIT_VSPLTH")) != NULL && *e) {
			if (strcmp(e, "pshufb") == 0 && ssse3)
				jit_info[PPC_I(VSPLTH)] = &exp_splat[0];
			else if (strcmp(e, "lw") == 0)
				jit_info[PPC_I(VSPLTH)] = &exp_splat[1];
			else
				fprintf(stderr, "JIT: experiment VSPLTH=%s refused\n", e);
		}
		if ((e = getenv("SS_JIT_VSPLTB")) != NULL && *e) {
			if (strcmp(e, "pshufb") == 0 && ssse3)
				jit_info[PPC_I(VSPLTB)] = &exp_splat[2];
			else if (strcmp(e, "zero") == 0 && ssse3)
				jit_info[PPC_I(VSPLTB)] = &exp_splat[3];
			else if (strcmp(e, "zero2") == 0 && ssse3) {
				jit_info[PPC_I(VSPLTB)] = &exp_splat[3];
				jit_vspltb_unaligned = true;
			}
			else
				fprintf(stderr, "JIT: experiment VSPLTB=%s refused\n", e);
		}
		fprintf(stderr, "JIT: experiment VSHIFT=%s VROT=%s VSPLTH=%s VSPLTB=%s\n",
				getenv("SS_JIT_VSHIFT") ? getenv("SS_JIT_VSHIFT") : "-",
				getenv("SS_JIT_VROT") ? getenv("SS_JIT_VROT") : "-",
				getenv("SS_JIT_VSPLTH") ? getenv("SS_JIT_VSPLTH") : "-",
				getenv("SS_JIT_VSPLTB") ? getenv("SS_JIT_VSPLTB") : "-");
#endif

#if defined(__x86_64__) || defined(_M_X64)
		// lvx and stvx reach guest memory at VMBaseDiff plus a 32-bit
		// displacement: left to the generic code when it lies beyond
		if ((uintptr)VMBaseDiff > 0x7fff0000) {
			fprintf(stderr, "JIT: guest memory at %p is beyond 2 GB: lvx and stvx are not compiled\n", (void *)VMBaseDiff);
			jit_info[PPC_I(LVX)] = jit_info[PPC_I(LVXL)] = &jit_not_available;
			jit_info[PPC_I(STVX)] = jit_info[PPC_I(STVXL)] = &jit_not_available;
		}
#endif
	}

	return true;
}

// Dispatch mid-level code generators
bool powerpc_jit::gen_vector_1(int mnemo, int vD)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int))jit_info[mnemo]->handler))(mnemo, vD);
}

bool powerpc_jit::gen_vector_2(int mnemo, int vD, int vA, int vB)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int))jit_info[mnemo]->handler))(mnemo, vD, vA, vB);
}

bool powerpc_jit::gen_vector_3(int mnemo, int vD, int vA, int vB, int vC)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int, int))jit_info[mnemo]->handler))(mnemo, vD, vA, vB, vC);
}

bool powerpc_jit::gen_vector_compare(int mnemo, int vD, int vA, int vB, bool Rc)
{
    if (jit_info[mnemo]->handler == (gen_handler_t)&powerpc_jit::gen_not_available) return false;
	return (this->*((bool (powerpc_jit::*)(int, int, int, int, bool))jit_info[mnemo]->handler))(mnemo, vD, vA, vB, Rc);
}


bool powerpc_jit::gen_not_available(int mnemo)
{
	return false;
}

bool powerpc_jit::gen_vector_generic_1(int mnemo, int vD)
{
	gen_load_ad_VD_VR(vD);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_2(int mnemo, int vD, int vA, int vB)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_3(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	gen_load_ad_V2_VR(vC);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	return true;
}

bool powerpc_jit::gen_vector_generic_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_vector_generic_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_record_cr6_VD();
	return true;
}

bool powerpc_jit::gen_vector_generic_load(int mnemo, int vD, int rA, int rB)
{
	// NOTE: T0/VD are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_load_vect_VD_T0(vD);
	return true;
}

bool powerpc_jit::gen_vector_generic_store(int mnemo, int vS, int rA, int rB)
{
	// NOTE: T0/VS are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_store_vect_VS_T0(vS);
	return true;
}

bool powerpc_jit::gen_vector_generic_load_word(int mnemo, int vD, int rA, int rB)
{
	// NOTE: T0/VD are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_load_word_VD_T0(vD);
	return true;
}

bool powerpc_jit::gen_vector_generic_store_word(int mnemo, int vS, int rA, int rB)
{
	// NOTE: T0/VS are clobbered in the following instructions!
	gen_load_T0_GPR(rB);
	if (rA != 0) {
		gen_load_T1_GPR(rA);
		gen_add_32_T0_T1();
	}
	gen_store_word_VS_T0(vS);
	return true;
}

#if PPC_PROFILE_REGS_USE
// XXX update reginfo[] counts for xPPC_GPR() accesses
static uint8 dummy_ppc_context[sizeof(powerpc_cpu)];
#define xPPC_CONTEXT	((powerpc_cpu *)dummy_ppc_context)
#else
#define xPPC_CONTEXT	((powerpc_cpu *)0)
#endif
#define xPPC_FIELD(M)	(((uintptr)&xPPC_CONTEXT->M) - (uintptr)xPPC_CONTEXT)
#define xPPC_GPR(N)		xPPC_FIELD(gpr(N))
#define xPPC_VR(N)		xPPC_FIELD(vr(N))
#define xPPC_CR			xPPC_FIELD(cr())
#define xPPC_VSCR		xPPC_FIELD(vscr())

#if defined(__i386__) || defined(__x86_64__)
/*
 *	X86 optimizations
 */

// mtvscr
bool powerpc_jit::gen_x86_mtvscr(int mnemo, int vD)
{
	gen_mov_32(x86_memory_operand(xPPC_VR(vD) + 3*4, REG_CPU_ID), REG_T0_ID);
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VSCR, REG_CPU_ID));
	return true;
}

// mfvscr
bool powerpc_jit::gen_x86_mfvscr(int mnemo, int vB)
{
	gen_xor_32(REG_T0_ID, REG_T0_ID);
	gen_mov_32(x86_memory_operand(xPPC_VSCR, REG_CPU_ID), REG_T1_ID);
#if SIZEOF_VOID_P == 8
	gen_mov_64(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 0*4, REG_CPU_ID));
#else
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 0*4, REG_CPU_ID));
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 1*4, REG_CPU_ID));
#endif
	gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vB) + 2*4, REG_CPU_ID));
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vB) + 3*4, REG_CPU_ID));
	return true;
}

// lvx, lvxl
bool powerpc_jit::gen_x86_lvx(int mnemo, int vD, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
#if SIZEOF_VOID_P == 8
	gen_mov_64(vm_memory_operand(0, REG_T0_ID), REG_T1_ID);
	gen_mov_64(vm_memory_operand(8, REG_T0_ID), REG_T2_ID);
	gen_bswap_64(REG_T1_ID);
	gen_bswap_64(REG_T2_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T1_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T2_ID);
	gen_mov_64(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 0, REG_CPU_ID));
	gen_mov_64(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 8, REG_CPU_ID));
#else
	gen_mov_32(vm_memory_operand(0*4, REG_T0_ID), REG_T1_ID);
	gen_mov_32(vm_memory_operand(1*4, REG_T0_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 0*4, REG_CPU_ID));
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 1*4, REG_CPU_ID));
	gen_mov_32(vm_memory_operand(2*4, REG_T0_ID), REG_T1_ID);
	gen_mov_32(vm_memory_operand(3*4, REG_T0_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, x86_memory_operand(xPPC_VR(vD) + 2*4, REG_CPU_ID));
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_VR(vD) + 3*4, REG_CPU_ID));
#endif
	return true;
}

// stvx, stvxl
bool powerpc_jit::gen_x86_stvx(int mnemo, int vS, int rA, int rB)
{
	// NOTE: primitive scheduling
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
#if SIZEOF_VOID_P == 8
	gen_mov_64(x86_memory_operand(xPPC_VR(vS) + 0, REG_CPU_ID), REG_T1_ID);
	gen_mov_64(x86_memory_operand(xPPC_VR(vS) + 8, REG_CPU_ID), REG_T2_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_bswap_64(REG_T1_ID);
	gen_bswap_64(REG_T2_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T1_ID);
	gen_rol_64(x86_immediate_operand(32), REG_T2_ID);
	gen_mov_64(REG_T1_ID, vm_memory_operand(0, REG_T0_ID));
	gen_mov_64(REG_T2_ID, vm_memory_operand(8, REG_T0_ID));
#else
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 0*4, REG_CPU_ID), REG_T1_ID);
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 1*4, REG_CPU_ID), REG_T2_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);
	gen_mov_32(REG_T1_ID, vm_memory_operand(0*4, REG_T0_ID));
	gen_mov_32(REG_T2_ID, vm_memory_operand(1*4, REG_T0_ID));
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 2*4, REG_CPU_ID), REG_T1_ID);
	gen_mov_32(x86_memory_operand(xPPC_VR(vS) + 3*4, REG_CPU_ID), REG_T2_ID);
	gen_bswap_32(REG_T1_ID);
	gen_bswap_32(REG_T2_ID);
	gen_mov_32(REG_T1_ID, vm_memory_operand(2*4, REG_T0_ID));
	gen_mov_32(REG_T2_ID, vm_memory_operand(3*4, REG_T0_ID));
#endif
	return true;
}

/*
 *	MMX optimizations
 */

// Generic MMX arith
bool powerpc_jit::gen_mmx_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_load_ad_VD_VR(vD);
	gen_load_ad_V0_VR(vA);
	gen_load_ad_V1_VR(vB);
	(this->*(jit_info[mnemo]->o.dyngen_handler))();
	gen_op_emms();
	return true;
}

// MMX comparison
bool powerpc_jit::gen_mmx_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_mmx_arith_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_record_cr6_VD();
	return true;
}

/*
 *	SSE optimizations
 */

// Record CR6 (vD contains the result of the CMP instruction)
void powerpc_jit::gen_sse_record_cr6(int vD)
{
	// NOTE: %ecx & %edx are caller saved registers and not static allocated at this time
	assert(REG_T2_ID != (int)X86_ECX && REG_T2_ID != (int)X86_EDX);
	gen_xor_32(X86_ECX, X86_ECX);										// xor %t0,%t0
	gen_xor_32(X86_EDX, X86_EDX);										// xor %t1,%t1
	gen_insn(X86_INSN_SSE_PS, X86_SSE_MOVMSK, vD, REG_T2_ID);			// movmskps %v0,%t2
	gen_cmp_32(x86_immediate_operand(0), REG_T2_ID);					// cmp $0,%t2
	gen_setcc(X86_CC_Z, X86_CL);										// sete %t0
	gen_cmp_32(x86_immediate_operand(0xf), REG_T2_ID);					// cmp $0xf,%t1
	gen_setcc(X86_CC_E, X86_DL);										// sete %t1
	gen_lea_32(x86_memory_operand(0, X86_ECX, X86_EDX, 4), REG_T2_ID);	// %t2 = %t0 + %t1*4
	gen_mov_32(x86_memory_operand(xPPC_CR, REG_CPU_ID), X86_ECX);		// mov $xPPC_CR(%cpu),%t0
	gen_shl_32(x86_immediate_operand(5), REG_T2_ID);					// %t2 holds new cr6
	gen_and_32(x86_immediate_operand(0xffffff0f), X86_ECX);				// and $0xffffff0f,%t0
	gen_or_32(X86_ECX, REG_T2_ID);										// or %t0,%t2
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_CR, REG_CPU_ID));		// mov %t0,$xPPC_CR(%cpu)
}

// Generic SSE arith
bool powerpc_jit::gen_sse_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	const uint16 insn = jit_info[mnemo]->o.value;
	gen_insn(insn >> 8, insn & 0xff, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// Generic SSE arith with swapped operands (ANDPS)
bool powerpc_jit::gen_sse_arith_s(int mnemo, int vD, int vA, int vB)
{
	return gen_sse_arith_2(mnemo, vD, vB, vA);
}

// SSE comparison (CMPPS)
bool powerpc_jit::gen_sse_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	// NOTE: this uses swapped operands for GT, GE (no change for EQ)
	gen_movaps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_cmpps(jit_info[mnemo]->o.value, x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	if (Rc)
		gen_sse_record_cr6(REG_V0_ID);
	return true;
}

// vmaddfp
bool powerpc_jit::gen_sse_vmaddfp(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_mulps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_addps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vnmsubfp
bool powerpc_jit::gen_sse_vnmsubfp(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_xorps(REG_V1_ID, REG_V1_ID);
	gen_mulps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_subps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_subps(REG_V0_ID, REG_V1_ID);
	gen_movaps(REG_V1_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsel
bool powerpc_jit::gen_sse_vsel(int mnemo, int vD, int vA, int vB, int vC)
{
	// NOTE: simplified into (vB & vC) | (vA & ~vC)
	gen_movaps(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_movaps(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
	gen_movaps(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V2_ID);
	gen_andps(REG_V0_ID, REG_V1_ID);
	gen_andnps(REG_V2_ID, REG_V0_ID);
	gen_orps(REG_V1_ID, REG_V0_ID);
	gen_movaps(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	SSE2 optimizations
 */

// Record CR6 (vD contains the result of the CMP instruction)
void powerpc_jit::gen_sse2_record_cr6(int vD)
{
	// NOTE: %ecx & %edx are caller saved registers and not static allocated at this time
	assert(REG_T2_ID != (int)X86_ECX && REG_T2_ID != (int)X86_EDX);
	gen_xor_32(X86_ECX, X86_ECX);										// xor %t0,%t0
	gen_xor_32(X86_EDX, X86_EDX);										// xor %t1,%t1
	gen_pmovmskb(vD, REG_T2_ID);										// pmovmskb %v0,%t2
	gen_cmp_32(x86_immediate_operand(0), REG_T2_ID);					// cmp $0,%t2
	gen_setcc(X86_CC_Z, X86_CL);										// sete %t0
	gen_cmp_32(x86_immediate_operand(0xffff), REG_T2_ID);				// cmp $0xffff,%t1
	gen_setcc(X86_CC_E, X86_EDX);										// sete %t1
	gen_lea_32(x86_memory_operand(0, X86_ECX, X86_EDX, 4), REG_T2_ID);	// %t2 = %t0 + %t1*4
	gen_mov_32(x86_memory_operand(xPPC_CR, REG_CPU_ID), X86_ECX);		// mov $xPPC_CR(%cpu),%t0
	gen_shl_32(x86_immediate_operand(5), REG_T2_ID);					// %t2 holds new cr6
	gen_and_32(x86_immediate_operand(0xffffff0f), X86_ECX);				// and $0xffffff0f,%t0
	gen_or_32(X86_ECX, REG_T2_ID);										// or %t0,%t2
	gen_mov_32(REG_T2_ID, x86_memory_operand(xPPC_CR, REG_CPU_ID));		// mov %t0,$xPPC_CR(%cpu)
}

// Generic SSE2 arith
bool powerpc_jit::gen_sse2_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	const uint16 insn = jit_info[mnemo]->o.value;
	gen_insn(insn >> 8, insn & 0xff, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// Generic SSE2 arith with swapped operands (PANDN)
bool powerpc_jit::gen_sse2_arith_s(int mnemo, int vD, int vA, int vB)
{
	return gen_sse2_arith_2(mnemo, vD, vB, vA);
}

// SSE2 comparison (PCMPEQ, PCMPGT)
bool powerpc_jit::gen_sse2_arith_c(int mnemo, int vD, int vA, int vB, bool Rc)
{
	gen_sse2_arith_2(mnemo, vD, vA, vB);
	if (Rc)
		gen_sse2_record_cr6(REG_V0_ID);
	return true;
}

// vsldoi
bool powerpc_jit::gen_sse2_vsldoi(int mnemo, int vD, int vA, int vB, int SH)
{
	// Optimize out vsldoi vX,vX,vB,0
	if (SH == 0 && vA == vD)
		return true;

	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	if (SH) {
		gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V0_ID, REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V1_ID, REG_V1_ID);
		gen_pslldq(x86_immediate_operand(SH), REG_V0_ID);
		gen_psrldq(x86_immediate_operand(16 - SH), REG_V1_ID);
		gen_por(REG_V1_ID, REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0x1b), REG_V0_ID, REG_V0_ID);
	}
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsel
bool powerpc_jit::gen_sse2_vsel(int mnemo, int vD, int vA, int vB, int vC)
{
	// NOTE: simplified into (vB & vC) | (vA & ~vC)
	gen_movdqa(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V2_ID);
	gen_pand(REG_V0_ID, REG_V1_ID);
	gen_pandn(REG_V2_ID, REG_V0_ID);
	gen_por(REG_V1_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	Vector splat instructions
 *
 *  Reference: "Optimizing subroutines in assembly language", Agner, table 13.6
 */

void powerpc_jit::gen_sse2_vsplat(int vD, int rValue)
{
	gen_movd_lx(rValue, REG_V0_ID);
	gen_pshufd(x86_immediate_operand(0), REG_V0_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
}

// vspltisb
bool powerpc_jit::gen_sse2_vspltisb(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(14), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(2), REG_V0_ID);
		gen_packuswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		gen_packsswb(REG_V0_ID, REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = ((uint8)SIMM) * 0x01010101;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
		break;
	}
	return true;
}

// vspltish
bool powerpc_jit::gen_sse2_vspltish(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(14), REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psrlw(x86_immediate_operand(15), REG_V0_ID);
		gen_psllw(x86_immediate_operand(2), REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqw(REG_V0_ID, REG_V0_ID);
		gen_psllw(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = ((uint16)SIMM) * 0x10001;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
		break;
	}
	return true;
}

// vspltisw
bool powerpc_jit::gen_sse2_vspltisw(int mnemo, int vD, int SIMM, int unused)
{
	switch (SIMM) {
	case 0:
		gen_pxor(REG_V0_ID, REG_V0_ID);
		goto commit;
	case 1:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		goto commit;
	case 2:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		gen_pslld(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	case 3:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(30), REG_V0_ID);
		goto commit;
	case 4:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_psrld(x86_immediate_operand(31), REG_V0_ID);
		gen_pslld(x86_immediate_operand(2), REG_V0_ID);
		goto commit;
	case -1:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		goto commit;
	case -2:
		gen_pcmpeqd(REG_V0_ID, REG_V0_ID);
		gen_pslld(x86_immediate_operand(1), REG_V0_ID);
		goto commit;
	{
	  commit:
		gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		break;
	}
	default:
		const uint32 value = SIMM;
		gen_mov_32(x86_immediate_operand(value), REG_T0_ID);
		gen_sse2_vsplat(vD, REG_T0_ID);
	}
	return true;
}

// vspltb
bool powerpc_jit::gen_sse2_vspltb(int mnemo, int vD, int UIMM, int vB)
{
	const int N = ev_mixed::byte_element(UIMM & 15);
	gen_mov_zx_8_32(x86_memory_operand(xPPC_VR(vB) + N * 1, REG_CPU_ID), REG_T0_ID);
	gen_imul_32(x86_immediate_operand(0x01010101), REG_T0_ID, REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

// vsplth
bool powerpc_jit::gen_sse2_vsplth(int mnemo, int vD, int UIMM, int vB)
{
	const int N = ev_mixed::half_element(UIMM & 7);
	gen_mov_zx_16_32(x86_memory_operand(xPPC_VR(vB) + N * 2, REG_CPU_ID), REG_T0_ID);
	gen_imul_32(x86_immediate_operand(0x10001), REG_T0_ID, REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

// vspltw
bool powerpc_jit::gen_sse2_vspltw(int mnemo, int vD, int UIMM, int vB)
{
	const int N = UIMM & 3;
	gen_mov_32(x86_memory_operand(xPPC_VR(vB) + N * 4, REG_CPU_ID), REG_T0_ID);
	gen_sse2_vsplat(vD, REG_T0_ID);
	return true;
}

/*
 *	SSSE3 optimizations
 */

uintptr powerpc_jit::gen_ssse3_vswap_mask(void)
{
	// We must get the following bytes in memory
	// 0x3 0x2 0x1 0x0 0x7 0x6 0x5 0x4 0xb 0xa 0x9 0x8 0xf 0xe 0xd 0xc
	static uintptr control_mask = 0;
	if (control_mask == 0) {
		static const uint8 value[16] = {
			0x03, 0x02, 0x01, 0x00, 0x07, 0x06, 0x05, 0x04,
			0x0b, 0x0a, 0x09, 0x08, 0x0f, 0x0e, 0x0d, 0x0c
		};
		control_mask = (uintptr)copy_data(value, sizeof(value));
	}
	return control_mask;
}

// lvx, lvxl
bool powerpc_jit::gen_ssse3_lvx(int mnemo, int vD, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);

	x86_memory_operand vswapmask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(vm_memory_operand(0, REG_T0_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, vswapmask, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// stvx, stvxl
bool powerpc_jit::gen_ssse3_stvx(int mnemo, int vS, int rA, int rB)
{
	gen_mov_32(x86_memory_operand(xPPC_GPR(rB), REG_CPU_ID), REG_T0_ID);
	if (rA != 0)
		gen_add_32(x86_memory_operand(xPPC_GPR(rA), REG_CPU_ID), REG_T0_ID);
	gen_and_32(x86_immediate_operand(-16), REG_T0_ID);

	x86_memory_operand vswapmask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(x86_memory_operand(xPPC_VR(vS), REG_CPU_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, vswapmask, REG_V0_ID);
	gen_movdqa(REG_V0_ID, vm_memory_operand(0, REG_T0_ID));
	return true;
}

// vperm
bool powerpc_jit::gen_ssse3_vperm(int mnemo, int vD, int vA, int vB, int vC)
{
	static uintptr zero_mask = 0;
	if (zero_mask == 0) {
		static const uint8 value[16] = {
			0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
			0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
		};
		zero_mask = (uintptr)copy_data(value, sizeof(value));
	}

	static uintptr index_mask = 0;
	if (index_mask == 0) {
		static const uint8 value[16] = {
			0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f,
			0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f
		};
		index_mask = (uintptr)copy_data(value, sizeof(value));
	};

	/*
	 * PROP_IMSB(T) = T.index|most significant bit of T.index (T.bit0 = T.bit3)
	 * --> used to handle one vector at a time
	 *
	 * T.A = PSHUFB(PROP_IMSB(vC & IndexMask), vA);
	 * T.B = PSHUFB(PROP_IMSB(vC & IndexMaxk) ^ ZeroMask, vB);
	 * vD = T.A | T.B
	 */
	x86_memory_operand swap_mask(gen_ssse3_vswap_mask(), X86_NOREG);
	gen_movdqa(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V2_ID);
	gen_movdqa(swap_mask, REG_V3_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_pand(x86_memory_operand(index_mask, X86_NOREG), REG_V2_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V2_ID);
	gen_movdqa(REG_V2_ID, REG_V1_ID);
	gen_psllq(x86_immediate_operand(3), REG_V2_ID);
	gen_pand(x86_memory_operand(zero_mask, X86_NOREG), REG_V2_ID);
	gen_por(REG_V2_ID, REG_V1_ID);
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V2_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V1_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V2_ID);
	gen_pxor(x86_memory_operand(zero_mask, X86_NOREG), REG_V1_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V1_ID, REG_V2_ID);
	gen_por(REG_V2_ID, REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V3_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	Splats in the vector unit: vspltw as one pshufd from the register in
 *	memory (word i is at offset 4i), vsplth and vspltb as a pshufb with a
 *	mask that names the element's bytes in every lane
 */

bool powerpc_jit::gen_sse2_vspltw_mem(int mnemo, int vD, int UIMM, int vB)
{
	const int N = UIMM & 3;
	gen_pshufd(x86_immediate_operand(N * 0x55), x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

bool powerpc_jit::gen_ssse3_vspltb(int mnemo, int vD, int UIMM, int vB)
{
	static uintptr masks[16];
	const int N = UIMM & 15;
	if (masks[N] == 0) {
		uint8 value[16];
		for (int i = 0; i < 16; i++)
			value[i] = ev_mixed::byte_element(N);
		masks[N] = (uintptr)copy_data(value, sizeof(value));
	}
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, x86_memory_operand(masks[N], X86_NOREG), REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

bool powerpc_jit::gen_ssse3_vsplth(int mnemo, int vD, int UIMM, int vB)
{
	static uintptr masks[8];
	const int N = UIMM & 7;
	if (masks[N] == 0) {
		const int offset = ev_mixed::half_element(N) * 2;
		uint8 value[16];
		for (int i = 0; i < 16; i += 2) {
			value[i] = offset;
			value[i + 1] = offset + 1;
		}
		masks[N] = (uintptr)copy_data(value, sizeof(value));
	}
	gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, x86_memory_operand(masks[N], X86_NOREG), REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	vslw, vsrw, vsraw and vrlw on the integer unit, a word at a time:
 *	x86 takes the count in %cl modulo 32, as AltiVec does. Each word is
 *	read before it is written, so vD may be vA or vB.
 */

bool powerpc_jit::gen_x86_vshift(int mnemo, int vD, int vA, int vB)
{
	for (int i = 0; i < 4; i++) {
		gen_mov_32(x86_memory_operand(xPPC_VR(vB) + 4 * i, REG_CPU_ID), X86_ECX);
		gen_mov_32(x86_memory_operand(xPPC_VR(vA) + 4 * i, REG_CPU_ID), REG_T0_ID);
		switch (mnemo) {
		case PPC_I(VSLW):	gen_shl_32(X86_CL, REG_T0_ID); break;
		case PPC_I(VSRW):	gen_shr_32(X86_CL, REG_T0_ID); break;
		case PPC_I(VSRAW):	gen_sar_32(X86_CL, REG_T0_ID); break;
		case PPC_I(VRLW):	gen_rol_32(X86_CL, REG_T0_ID); break;
		default:			abort();
		}
		gen_mov_32(REG_T0_ID, x86_memory_operand(xPPC_VR(vD) + 4 * i, REG_CPU_ID));
	}
	return true;
}

/*
 *	AVX2: VEX three-operand forms, per-element shifts and broadcasts.
 *	VEX.128 forms clear the upper halves of the ymm registers, so the
 *	legacy SSE code that follows pays no transition penalty.
 */

// Four words of VALUE in the constant pool
uintptr powerpc_jit::gen_avx2_constant(uint32 value)
{
	const uint32 words[4] = { value, value, value, value };
	return (uintptr)copy_data((const uint8 *)words, sizeof(words));
}

// vadduwm, vand, vxor: the SSE2 op in its VEX form (no move saved)
bool powerpc_jit::gen_avx2_arith_2(int mnemo, int vD, int vA, int vB)
{
	gen_vmovdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_vpop(jit_info[mnemo]->o.value & 0xff, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID, REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsel: (vB & vC) | (vA & ~vC)
bool powerpc_jit::gen_avx2_vsel(int mnemo, int vD, int vA, int vB, int vC)
{
	gen_vmovdqa(x86_memory_operand(xPPC_VR(vC), REG_CPU_ID), REG_V0_ID);
	gen_vpop(X86_SSE_PAND, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID, REG_V1_ID);
	gen_vpop(X86_SSE_PANDN, x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID, REG_V0_ID);
	gen_vpop(X86_SSE_POR, REG_V1_ID, REG_V0_ID, REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vspltb, vsplth, vspltw: every element is the same, so the order of
// the elements in memory does not matter
bool powerpc_jit::gen_avx2_vspltb(int mnemo, int vD, int UIMM, int vB)
{
	gen_vpbroadcastb(x86_memory_operand(xPPC_VR(vB) + ev_mixed::byte_element(UIMM & 15), REG_CPU_ID), REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

bool powerpc_jit::gen_avx2_vsplth(int mnemo, int vD, int UIMM, int vB)
{
	gen_vpbroadcastw(x86_memory_operand(xPPC_VR(vB) + ev_mixed::half_element(UIMM & 7) * 2, REG_CPU_ID), REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

bool powerpc_jit::gen_avx2_vspltw(int mnemo, int vD, int UIMM, int vB)
{
	gen_vpbroadcastd(x86_memory_operand(xPPC_VR(vB) + (UIMM & 3) * 4, REG_CPU_ID), REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vslw, vsrw, vsraw: counts are taken modulo 32
bool powerpc_jit::gen_avx2_vshift(int mnemo, int vD, int vA, int vB)
{
	static uintptr mask31 = 0;
	if (mask31 == 0)
		mask31 = gen_avx2_constant(31);
	gen_vmovdqa(x86_memory_operand(mask31, X86_NOREG), REG_V1_ID);
	gen_vpop(X86_SSE_PAND, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID, REG_V1_ID);
	gen_vmovdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	switch (mnemo) {
	case PPC_I(VSLW):	gen_vpsllvd(REG_V1_ID, REG_V0_ID, REG_V0_ID); break;
	case PPC_I(VSRW):	gen_vpsrlvd(REG_V1_ID, REG_V0_ID, REG_V0_ID); break;
	case PPC_I(VSRAW):	gen_vpsravd(REG_V1_ID, REG_V0_ID, REG_V0_ID); break;
	default:			abort();
	}
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vrlw: (x << n) | (x >> (32 - n)); a count of 32 gives 0, so n = 0 holds
bool powerpc_jit::gen_avx2_vrlw(int mnemo, int vD, int vA, int vB)
{
	static uintptr mask31 = 0, thirty_two = 0;
	if (mask31 == 0)
		mask31 = gen_avx2_constant(31);
	if (thirty_two == 0)
		thirty_two = gen_avx2_constant(32);
	gen_vmovdqa(x86_memory_operand(mask31, X86_NOREG), REG_V1_ID);
	gen_vpop(X86_SSE_PAND, x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID, REG_V1_ID);
	gen_vmovdqa(x86_memory_operand(thirty_two, X86_NOREG), REG_V2_ID);
	gen_vpop(X86_SSE_PSUBD, REG_V1_ID, REG_V2_ID, REG_V2_ID);
	gen_vmovdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	gen_vpsrlvd(REG_V2_ID, REG_V0_ID, REG_V2_ID);
	gen_vpsllvd(REG_V1_ID, REG_V0_ID, REG_V0_ID);
	gen_vpop(X86_SSE_POR, REG_V2_ID, REG_V0_ID, REG_V0_ID);
	gen_vmovdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

/*
 *	Experiment: SSE forms of the word shifts, vrlw and the splats,
 *	chosen by SS_JIT_VSHIFT, SS_JIT_VROT, SS_JIT_VSPLTH, SS_JIT_VSPLTB
 */

uintptr powerpc_jit::gen_sse_words(uint32 w0, uint32 w1, uint32 w2, uint32 w3)
{
	const uint32 words[4] = { w0, w1, w2, w3 };
	return (uintptr)copy_data((const uint8 *)words, sizeof(words));
}

// vslw, vsrw, vsraw: the whole of vA shifted by each word's count in
// turn, and that word kept (pblendw with SSE4.1, masks with SSE2)
bool powerpc_jit::gen_sse_vshift_lane(int mnemo, int vD, int vA, int vB)
{
	static uintptr c31 = 0, lanes[4];
	if (c31 == 0) {
		c31 = gen_sse_words(31, 0, 0, 0);
		for (int i = 0; i < 4; i++)
			lanes[i] = gen_sse_words(i == 0 ? ~0u : 0, i == 1 ? ~0u : 0, i == 2 ? ~0u : 0, i == 3 ? ~0u : 0);
	}
	const bool blend = jit_vshift_mode == VS_LANE41;
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	for (int i = 0; i < 4; i++) {
		const int dst = i == 0 ? REG_V3_ID : REG_V2_ID;
		gen_movd_lx(x86_memory_operand(xPPC_VR(vB) + 4 * i, REG_CPU_ID), REG_V1_ID);
		gen_pand(x86_memory_operand(c31, X86_NOREG), REG_V1_ID);
		gen_movdqa(REG_V0_ID, dst);
		switch (mnemo) {
		case PPC_I(VSLW):	gen_pslld(REG_V1_ID, dst); break;
		case PPC_I(VSRW):	gen_psrld(REG_V1_ID, dst); break;
		case PPC_I(VSRAW):	gen_psrad(REG_V1_ID, dst); break;
		default:			abort();
		}
		if (blend) {
			if (i > 0)
				gen_pblendw(x86_immediate_operand(3 << (2 * i)), REG_V2_ID, REG_V3_ID);
		}
		else {
			gen_pand(x86_memory_operand(lanes[i], X86_NOREG), dst);
			if (i > 0)
				gen_por(REG_V2_ID, REG_V3_ID);
		}
	}
	gen_movdqa(REG_V3_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vslw, vsrw, vsraw, vrlw by multiplication: 2^n (left) or 2^(31-n)
// (right) is made as a float and converted (2^31 comes out as
// 0x80000000, which is right), then pmuludq gives the 64-bit products
// of the even and the odd words. vslw takes the low halves, vrlw ORs
// the halves, vsrw takes bits 31-62; vsraw does vsrw on x ^ sign and
// XORs the sign back. With SS_JIT_VSHIFT=mul41, vslw is one pmulld.
bool powerpc_jit::gen_sse_vshift_mul(int mnemo, int vD, int vA, int vB)
{
	static uintptr c31 = 0, one = 0, two31 = 0;
	if (c31 == 0) {
		c31 = gen_avx2_constant(31);
		one = gen_avx2_constant(0x3f800000);
		two31 = gen_avx2_constant(0x4f000000);
	}
	const bool left = mnemo == PPC_I(VSLW) || mnemo == PPC_I(VRLW);
	if (left) {
		gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V1_ID);
		gen_pand(x86_memory_operand(c31, X86_NOREG), REG_V1_ID);
		gen_pslld(x86_immediate_operand(23), REG_V1_ID);
		gen_paddd(x86_memory_operand(one, X86_NOREG), REG_V1_ID);
	}
	else {
		gen_movdqa(x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V2_ID);
		gen_pand(x86_memory_operand(c31, X86_NOREG), REG_V2_ID);
		gen_pslld(x86_immediate_operand(23), REG_V2_ID);
		gen_movdqa(x86_memory_operand(two31, X86_NOREG), REG_V1_ID);
		gen_psubd(REG_V2_ID, REG_V1_ID);
	}
	gen_cvttps2dq(REG_V1_ID, REG_V1_ID);
	if (mnemo == PPC_I(VSLW) && jit_vshift_mode == VS_MUL41) {
		gen_pmulld(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V1_ID);
		gen_movdqa(REG_V1_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
		return true;
	}
	gen_movdqa(x86_memory_operand(xPPC_VR(vA), REG_CPU_ID), REG_V0_ID);
	if (mnemo == PPC_I(VSRAW)) {
		gen_movdqa(REG_V0_ID, REG_V3_ID);
		gen_psrad(x86_immediate_operand(31), REG_V3_ID);
		gen_pxor(REG_V3_ID, REG_V0_ID);
	}
	gen_pshufd(x86_immediate_operand(0xf5), REG_V0_ID, REG_V2_ID);
	gen_pmuludq(REG_V1_ID, REG_V0_ID);
	gen_pshufd(x86_immediate_operand(0xf5), REG_V1_ID, REG_V1_ID);
	gen_pmuludq(REG_V1_ID, REG_V2_ID);
	switch (mnemo) {
	case PPC_I(VSLW):
		gen_shufps(x86_immediate_operand(0x88), REG_V2_ID, REG_V0_ID);
		break;
	case PPC_I(VRLW):
		gen_movdqa(REG_V0_ID, REG_V1_ID);
		gen_shufps(x86_immediate_operand(0x88), REG_V2_ID, REG_V0_ID);
		gen_shufps(x86_immediate_operand(0xdd), REG_V2_ID, REG_V1_ID);
		gen_por(REG_V1_ID, REG_V0_ID);
		break;
	default:
		gen_psrlq(x86_immediate_operand(31), REG_V0_ID);
		gen_psrlq(x86_immediate_operand(31), REG_V2_ID);
		gen_shufps(x86_immediate_operand(0x88), REG_V2_ID, REG_V0_ID);
		break;
	}
	gen_pshufd(x86_immediate_operand(0xd8), REG_V0_ID, REG_V0_ID);
	if (mnemo == PPC_I(VSRAW))
		gen_pxor(REG_V3_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vsplth: pshuflw or pshufhw from memory, then pshufd
bool powerpc_jit::gen_sse2_vsplth_lw(int mnemo, int vD, int UIMM, int vB)
{
	const int h = ev_mixed::half_element(UIMM & 7);
	if (h < 4) {
		gen_pshuflhw(x86_immediate_operand((h & 3) * 0x55), x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0x00), REG_V0_ID, REG_V0_ID);
	}
	else {
		gen_pshufhw(x86_immediate_operand((h & 3) * 0x55), x86_memory_operand(xPPC_VR(vB), REG_CPU_ID), REG_V0_ID);
		gen_pshufd(x86_immediate_operand(0xaa), REG_V0_ID, REG_V0_ID);
	}
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}

// vspltb: the byte's word by movd, the byte moved to the bottom, and
// pshufb by a zero mask (no constant to load)
bool powerpc_jit::gen_ssse3_vspltb_zero(int mnemo, int vD, int UIMM, int vB)
{
	const int off = ev_mixed::byte_element(UIMM & 15);
	// zero2: four bytes from the byte on (up to three past vB's end,
	// still in the registers), so the byte is first and needs no shift
	if (jit_vspltb_unaligned)
		gen_movd_lx(x86_memory_operand(xPPC_VR(vB) + off, REG_CPU_ID), REG_V0_ID);
	else {
		gen_movd_lx(x86_memory_operand(xPPC_VR(vB) + (off & ~3), REG_CPU_ID), REG_V0_ID);
		if (off & 3)
			gen_psrld(x86_immediate_operand(8 * (off & 3)), REG_V0_ID);
	}
	gen_pxor(REG_V1_ID, REG_V1_ID);
	gen_insn(X86_INSN_SSE_3P, X86_SSSE3_PSHUFB, REG_V1_ID, REG_V0_ID);
	gen_movdqa(REG_V0_ID, x86_memory_operand(xPPC_VR(vD), REG_CPU_ID));
	return true;
}
#endif

#endif //ENABLE_DYNGEN
