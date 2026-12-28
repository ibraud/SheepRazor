/*
 *  isa_test.inc - Recorded results for every instruction (tests/isa)
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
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

/*
 *  Included by sheepshaver_glue.cpp. With SS_ISA_TEST=check, record or
 *  dump, the emulator runs this before it loads the ROM (none is needed)
 *  and exits. tests/isa/run.sh sets it up.
 *
 *  A row is one instruction of the decode table, or a variant of one (its
 *  Rc form, its T or A bit). For each of the row's input classes, each
 *  register shape (distinct registers, or the destination shared with a
 *  source) and each immediate, a fixed set of cases runs: the whole
 *  register state and a 1 KB memory window are filled from a generator
 *  seeded by the row, class, shape and immediate, the operands from the
 *  class; then the instruction runs, followed by the emulator's
 *  EXEC_RETURN opcode. All of the state afterwards goes into one 64-bit
 *  FNV-1a digest per row and class: a line of tests/isa/baseline.txt.
 *  Address registers are kept relative to the window, so that the digest
 *  is the same whatever address the host gave the guest's RAM.
 *
 *  Ways to run each case (legs):
 *    interp        the interpreter; the routine is [op, EXEC_RETURN]
 *    jit           the JIT (AArch64, or dyngen on x86 hosts), the same
 *                  routine, so the op starts its own block
 *    jit-block     the JIT, with the op inside a longer block whose
 *                  other instructions change nothing
 *    interp-block  the longer routine, interpreted; it must leave the
 *                  same state as interp (a check of the test itself)
 *  The baseline is recorded from the interpreter. Every leg on every host
 *  is checked against the same file; a difference that is right for a
 *  host or leg is listed in tests/isa/exceptions.txt, with its reason.
 *
 *  The test detects change; it does not say which result is right.
 */

#include <fenv.h>
#include <string>
#include <map>
#include <vector>

enum { ISA_WIN_SIZE = 0x400 };		// The memory window, around a 16 KB boundary

// Guest addresses in low memory (mapped on every host, as RAM or as the
// low-memory area): the target of the absolute branches, and the windows
// of the rA = 0 shapes, whose address is the displacement itself or 0
enum { ISA_ABS = 0x1000, ISA_LWIN = 0x1e00, ISA_ZWIN = 0 };

// The state a case sets and reads back
struct isa_state {
	uint32 gpr[32];
	uint64 fpr[32];
	uint32 vr[32][4];		// Words in guest order
	uint32 cr, xer, lr, ctr, fpscr, vscr;
	// The integer and FP rows' extra state: VRSAVE, the reservation (its
	// address relative to the window), where the routine ended (0 at its
	// own end; a branch's targets are 1 to 3; 4 at its end, through the
	// illegal instruction's path, as a trap taken goes; 0xff anywhere
	// else) and the
	// host's rounding mode, numbered as FPSCR[RN] numbers it (4 for none
	// of the four), which mtfsf and its kind change. All 0 in the AltiVec
	// rows, and not in their digest.
	uint32 vrsave, rsv_valid, rsv_addr, exit, hostrn;
	uint8 mem[ISA_WIN_SIZE];
};

// splitmix64
struct isa_rng {
	uint64 s;
	uint64 next() {
		uint64 z = (s += 0x9e3779b97f4a7c15ULL);
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
		return z ^ (z >> 31);
	}
	uint32 u32() { return (uint32)(next() >> 32); }
	uint32 below(uint32 n) { return (uint32)(((next() >> 32) * n) >> 32); }
};

// FNV-1a, 64 bits
static const uint64 ISA_FNV_BASIS = 0xcbf29ce484222325ULL;
static inline uint64 isa_fnv8(uint64 h, uint32 b) { return (h ^ (b & 0xff)) * 0x100000001b3ULL; }
static inline uint64 isa_fnv32(uint64 h, uint32 v)
{
	h = isa_fnv8(h, v >> 24); h = isa_fnv8(h, v >> 16);
	h = isa_fnv8(h, v >> 8); return isa_fnv8(h, v);
}
static uint64 isa_fnv_str(const char *s)
{
	uint64 h = ISA_FNV_BASIS;
	while (*s)
		h = isa_fnv8(h, (uint8)*s++);
	return h;
}

// The state's digest; bias[i] is taken from GPR i, which held an address.
// ext: an integer or FP row, whose extra state is always in the digest
// (the AltiVec rows' digests are as they were before it existed).
static uint64 isa_digest(uint64 h, const isa_state &s, const uint32 *bias, bool ext)
{
	for (int i = 0; i < 32; i++)
		h = isa_fnv32(h, s.gpr[i] - bias[i]);
	for (int i = 0; i < 32; i++) {
		h = isa_fnv32(h, (uint32)(s.fpr[i] >> 32));
		h = isa_fnv32(h, (uint32)s.fpr[i]);
	}
	for (int i = 0; i < 32; i++)
		for (int k = 0; k < 4; k++)
			h = isa_fnv32(h, s.vr[i][k]);
	h = isa_fnv32(h, s.cr); h = isa_fnv32(h, s.xer);
	h = isa_fnv32(h, s.lr); h = isa_fnv32(h, s.ctr);
	h = isa_fnv32(h, s.fpscr); h = isa_fnv32(h, s.vscr);
	for (int i = 0; i < ISA_WIN_SIZE; i++)
		h = isa_fnv8(h, s.mem[i]);
	if (ext || s.vrsave || s.rsv_valid || s.rsv_addr || s.exit || s.hostrn) {
		h = isa_fnv32(h, s.vrsave); h = isa_fnv32(h, s.rsv_valid);
		h = isa_fnv32(h, s.rsv_addr); h = isa_fnv32(h, s.exit);
		h = isa_fnv32(h, s.hostrn);
	}
	return h;
}

// '*' and '?' only; a comma separates alternatives in isa_glob_list()
static bool isa_glob(const char *p, const char *pe, const char *s)
{
	const char *star = NULL, *ss = NULL;
	while (*s) {
		if (p < pe && *p == '*') { star = p++; ss = s; }
		else if (p < pe && (*p == '?' || *p == *s)) { p++; s++; }
		else if (star) { p = star + 1; s = ++ss; }
		else return false;
	}
	while (p < pe && *p == '*')
		p++;
	return p == pe;
}

static bool isa_glob_list(const char *list, const char *s)
{
	for (;;) {
		const char *e = strchr(list, ',');
		if (isa_glob(list, e ? e : list + strlen(list), s))
			return true;
		if (!e)
			return false;
		list = e + 1;
	}
}

/*
 *  The rows
 */

// Operand layouts
enum {
	IL_DAB,			// vD, vA, vB
	IL_DB,			// vD, vB
	IL_DABC,		// vD, vA, vB, vC
	IL_DUB,			// vD, UIMM, vB
	IL_DSI,			// vD, SIMM
	IL_SLDOI,		// vD, vA, vB, SH
	IL_LOAD,		// vD, rA|0, rB
	IL_STORE,		// vS, rA|0, rB
	IL_LVS,			// vD, rA|0, rB, no memory access
	IL_DST,			// rA, rB, STRM
	IL_DSS,			// STRM
	IL_MFVSCR,		// vD
	IL_MTVSCR,		// vB
	// The integer, FP, load and store, branch, CR and SPR rows. Their
	// operands' roles are in isa_roles.
	IL_EXT_FIRST,
	IL_G_DAB = IL_EXT_FIRST,	// rD, rA, rB
	IL_G_DA,		// rD, rA
	IL_G_DAI,		// rD, rA, SIMM
	IL_G_DA0I,		// rD, rA|0, SIMM
	IL_G_ASB,		// rA, rS, rB
	IL_G_AS,		// rA, rS
	IL_G_ASH,		// rA, rS, SH
	IL_G_ASI,		// rA, rS, UIMM
	IL_RLWINM,		// rA, rS, SH, MB, ME
	IL_RLWIMI,		// the same, and rA is read
	IL_RLWNM,		// rA, rS, rB, MB, ME
	IL_CMP,			// crfD, rA, rB
	IL_CMPI,		// crfD, rA, SIMM or UIMM
	IL_TW,			// TO, rA, rB
	IL_TWI,			// TO, rA, SIMM
	IL_CRL,			// crbD, crbA, crbB
	IL_MCRF,		// crfD, crfS
	IL_MCRXR,		// crfD
	IL_GD,			// rD
	IL_MFTB,		// rD, which holds a time: not compared
	IL_MTCRF,		// FXM, rS
	IL_MTSPR,		// rS
	IL_MFFS,		// frD
	IL_MTFSF,		// FM, frB
	IL_MTFSFI,		// crfD, IMM
	IL_MTFSB,		// crbD
	IL_MCRFS,		// crfD, crfS
	IL_F_DAB,		// frD, frA, frB
	IL_F_DAC,		// frD, frA, frC
	IL_F_DACB,		// frD, frA, frC, frB
	IL_F_DB,		// frD, frB
	IL_F_CMP,		// crfD, frA, frB
	IL_LD, IL_LDU, IL_LDX, IL_LDUX,		// rD, d(rA|0) or (rA|0, rB); the u forms update rA
	IL_ST, IL_STU, IL_STX, IL_STUX,		// rS
	IL_FLD, IL_FLDU, IL_FLDX, IL_FLDUX,	// frD
	IL_FST, IL_FSTU, IL_FSTX, IL_FSTUX,	// frS
	IL_LWARX,		// rD, rA|0, rB
	IL_STWCX,		// rS, rA|0, rB
	IL_ECIWX,		// rD, rA|0, rB, but rD is never written here
	IL_LMW, IL_STMW,	// rD to r31, d(rA|0)
	IL_LSWI, IL_STSWI,	// rD and on, rA|0, NB
	IL_LSWX, IL_STSWX,	// rD and on, rA|0, rB, XER's byte count
	IL_CACHE,		// rA|0, rB: a 32-byte line
	IL_NONE,		// no operands
	IL_B,			// LI
	IL_BC,			// BO, BI, BD
	IL_BCLR,		// BO, BI
	IL_BCCTR,		// BO, BI
	IL_COUNT
};

// Immediates: each value gets its own routine
enum {
	II_NONE, II_U2, II_U3, II_U4, II_U5, II_S5, II_SH4, II_STRM,
	II_SIMM,		// isa_edge16, as SIMM or UIMM
	II_DISP,		// isa_disp; with rA = 0, an address in the low window
	II_SH5,			// 0 to 31 in the rB field
	II_RLW,			// isa_rlw: SH, MB, ME
	II_RLWNM,		// isa_rlwnm: MB, ME
	II_FXM, II_FM,	// isa_fxm, as mtcrf's FXM or mtfsf's FM
	II_FSFI,		// isa_fsfi: crfD, IMM
	II_FSB,			// 0 to 31: the FPSCR bit
	II_NB,			// isa_nb
	II_CRFS,		// 0 to 7
	II_BRL,			// LI +0x40, -0x40
	II_BRA,			// LI ISA_ABS
	II_BCR,			// isa_bo13, each with BD +0x40 and -0x40
	II_BCA,			// isa_bo13, BD ISA_ABS
	II_BO13, II_BO7	// isa_bo13, isa_bo7
};

// Input classes
enum { IC_EDGE, IC_RAND, IC_FP, IC_FPX, IC_ALIGN, IC_PAGE, IC_EA, IC_ANY, IC_MSUM, IC_COUNT };
static const char *const isa_class_names[IC_COUNT] = {
	"edge", "rand", "fp", "fpx", "align", "page", "ea", "any", "msum"
};

struct isa_row {
	const char *name;		// As the decode table names it
	const char *variant;	// Or NULL
	uint32 op;				// The opcode with no operand fields
	uint8 layout, imm;
	uint16 classes;
	uint8 size;				// Bytes a load or store moves; a cache line's 32
};

#define ISA_V(xo)		((4u << 26) | (xo))
#define ISA_X(xo)		((31u << 26) | ((xo) << 1))
#define ISA_CI			((1 << IC_EDGE) | (1 << IC_RAND))
#define ISA_CF			((1 << IC_FP) | (1 << IC_FPX))
#define ISA_CM			((1 << IC_ALIGN) | (1 << IC_PAGE))
#define ISA_CR			(1 << IC_RAND)
#define ISA_CB			(1 << IC_ANY)
#define ISA_PO(p)		((uint32)(p) << 26)
#define ISA_XL(xo)		((19u << 26) | ((xo) << 1))
#define ISA_XF(xo)		((63u << 26) | ((xo) << 1))
#define ISA_AS(xo)		((59u << 26) | ((xo) << 1))
#define ISA_SPRF(n)		((((n) & 0x1f) << 16) | (((n) >> 5) << 11))
#define ISA_ROW(n, xo, l, i, c)	{ n, NULL, ISA_V(xo), l, i, c }
#define ISA_INT(n, xo)	ISA_ROW(n, xo, IL_DAB, II_NONE, ISA_CI)
#define ISA_FP(n, xo)	ISA_ROW(n, xo, IL_DAB, II_NONE, ISA_CF)
#define ISA_CMP(n, xo, c)	ISA_ROW(n, xo, IL_DAB, II_NONE, c), { n, ".", ISA_V(xo) | 0x400, IL_DAB, II_NONE, c }
#define ISA_MEM(n, xo, l, c)	{ n, NULL, ISA_X(xo), l, II_NONE, c }
#define ISA_E(n, v, op, l, i, c, sz)	{ n, v, op, l, i, c, sz }
#define ISA_E2(n, op, l, i, c)	ISA_E(n, NULL, op, l, i, c, 0), ISA_E(n, ".", (op) | 1, l, i, c, 0)
#define ISA_E4(n, op, l)		ISA_E2(n, op, l, II_NONE, ISA_CI), ISA_E(n, "o", (op) | 0x400, l, II_NONE, ISA_CI, 0), \
								ISA_E(n, "o.", (op) | 0x401, l, II_NONE, ISA_CI, 0)

static const isa_row isa_rows[] = {
	// AltiVec: integer, two sources
	ISA_INT("vaddcuw", 384), ISA_INT("vaddsbs", 768), ISA_INT("vaddshs", 832), ISA_INT("vaddsws", 896),
	ISA_INT("vaddubm", 0), ISA_INT("vaddubs", 512), ISA_INT("vadduhm", 64), ISA_INT("vadduhs", 576),
	ISA_INT("vadduwm", 128), ISA_INT("vadduws", 640),
	ISA_INT("vand", 1028), ISA_INT("vandc", 1092), ISA_INT("vnor", 1284), ISA_INT("vor", 1156), ISA_INT("vxor", 1220),
	ISA_INT("vavgsb", 1282), ISA_INT("vavgsh", 1346), ISA_INT("vavgsw", 1410),
	ISA_INT("vavgub", 1026), ISA_INT("vavguh", 1090), ISA_INT("vavguw", 1154),
	ISA_INT("vmaxsb", 258), ISA_INT("vmaxsh", 322), ISA_INT("vmaxsw", 386),
	ISA_INT("vmaxub", 2), ISA_INT("vmaxuh", 66), ISA_INT("vmaxuw", 130),
	ISA_INT("vminsb", 770), ISA_INT("vminsh", 834), ISA_INT("vminsw", 898),
	ISA_INT("vminub", 514), ISA_INT("vminuh", 578), ISA_INT("vminuw", 642),
	ISA_INT("vmrghb", 12), ISA_INT("vmrghh", 76), ISA_INT("vmrghw", 140),
	ISA_INT("vmrglb", 268), ISA_INT("vmrglh", 332), ISA_INT("vmrglw", 396),
	ISA_INT("vmulesb", 776), ISA_INT("vmulesh", 840), ISA_INT("vmuleub", 520), ISA_INT("vmuleuh", 584),
	ISA_INT("vmulosb", 264), ISA_INT("vmulosh", 328), ISA_INT("vmuloub", 8), ISA_INT("vmulouh", 72),
	ISA_INT("vpkpx", 782), ISA_INT("vpkshss", 398), ISA_INT("vpkshus", 270), ISA_INT("vpkswss", 462),
	ISA_INT("vpkswus", 334), ISA_INT("vpkuhum", 14), ISA_INT("vpkuhus", 142), ISA_INT("vpkuwum", 78),
	ISA_INT("vpkuwus", 206),
	ISA_INT("vrlb", 4), ISA_INT("vrlh", 68), ISA_INT("vrlw", 132),
	ISA_INT("vsl", 452), ISA_INT("vslb", 260), ISA_INT("vslh", 324), ISA_INT("vslo", 1036), ISA_INT("vslw", 388),
	ISA_INT("vsr", 708), ISA_INT("vsrab", 772), ISA_INT("vsrah", 836), ISA_INT("vsraw", 900),
	ISA_INT("vsrb", 516), ISA_INT("vsrh", 580), ISA_INT("vsro", 1100), ISA_INT("vsrw", 644),
	ISA_INT("vsubcuw", 1408), ISA_INT("vsubsbs", 1792), ISA_INT("vsubshs", 1856), ISA_INT("vsubsws", 1920),
	ISA_INT("vsububm", 1024), ISA_INT("vsububs", 1536), ISA_INT("vsubuhm", 1088), ISA_INT("vsubuhs", 1600),
	ISA_INT("vsubuwm", 1152), ISA_INT("vsubuws", 1664),
	ISA_INT("vsumsws", 1928), ISA_INT("vsum2sws", 1672), ISA_INT("vsum4sbs", 1800),
	ISA_INT("vsum4shs", 1608), ISA_INT("vsum4ubs", 1544),
	// Floating point, two sources
	ISA_FP("vaddfp", 10), ISA_FP("vsubfp", 74), ISA_FP("vmaxfp", 1034), ISA_FP("vminfp", 1098),
	// One source
	ISA_ROW("vexptefp", 394, IL_DB, II_NONE, ISA_CF), ISA_ROW("vlogefp", 458, IL_DB, II_NONE, ISA_CF),
	ISA_ROW("vrefp", 266, IL_DB, II_NONE, ISA_CF), ISA_ROW("vrsqrtefp", 330, IL_DB, II_NONE, ISA_CF),
	ISA_ROW("vrfim", 714, IL_DB, II_NONE, ISA_CF), ISA_ROW("vrfin", 522, IL_DB, II_NONE, ISA_CF),
	ISA_ROW("vrfip", 650, IL_DB, II_NONE, ISA_CF), ISA_ROW("vrfiz", 586, IL_DB, II_NONE, ISA_CF),
	ISA_ROW("vupkhpx", 846, IL_DB, II_NONE, ISA_CI), ISA_ROW("vupkhsb", 526, IL_DB, II_NONE, ISA_CI),
	ISA_ROW("vupkhsh", 590, IL_DB, II_NONE, ISA_CI), ISA_ROW("vupklpx", 974, IL_DB, II_NONE, ISA_CI),
	ISA_ROW("vupklsb", 654, IL_DB, II_NONE, ISA_CI), ISA_ROW("vupklsh", 718, IL_DB, II_NONE, ISA_CI),
	// An immediate and one source; an immediate alone
	ISA_ROW("vcfsx", 842, IL_DUB, II_U5, ISA_CI), ISA_ROW("vcfux", 778, IL_DUB, II_U5, ISA_CI),
	ISA_ROW("vctsxs", 970, IL_DUB, II_U5, ISA_CF), ISA_ROW("vctuxs", 906, IL_DUB, II_U5, ISA_CF),
	ISA_ROW("vspltb", 524, IL_DUB, II_U4, ISA_CI), ISA_ROW("vsplth", 588, IL_DUB, II_U3, ISA_CI),
	ISA_ROW("vspltw", 652, IL_DUB, II_U2, ISA_CI),
	ISA_ROW("vspltisb", 780, IL_DSI, II_S5, 1 << IC_RAND), ISA_ROW("vspltish", 844, IL_DSI, II_S5, 1 << IC_RAND),
	ISA_ROW("vspltisw", 908, IL_DSI, II_S5, 1 << IC_RAND),
	// Three sources
	ISA_ROW("vmhaddshs", 32, IL_DABC, II_NONE, ISA_CI), ISA_ROW("vmhraddshs", 33, IL_DABC, II_NONE, ISA_CI),
	ISA_ROW("vmladduhm", 34, IL_DABC, II_NONE, ISA_CI), ISA_ROW("vmsumubm", 36, IL_DABC, II_NONE, ISA_CI),
	ISA_ROW("vmsummbm", 37, IL_DABC, II_NONE, ISA_CI), ISA_ROW("vmsumuhm", 38, IL_DABC, II_NONE, ISA_CI),
	ISA_ROW("vmsumuhs", 39, IL_DABC, II_NONE, ISA_CI), ISA_ROW("vmsumshm", 40, IL_DABC, II_NONE, ISA_CI),
	ISA_ROW("vmsumshs", 41, IL_DABC, II_NONE, ISA_CI), ISA_ROW("vsel", 42, IL_DABC, II_NONE, ISA_CI),
	ISA_ROW("vperm", 43, IL_DABC, II_NONE, ISA_CI),
	// The multiply-sums and the halfword multiply-adds, with their edges (class msum)
	ISA_ROW("vmhaddshs", 32, IL_DABC, II_NONE, 1 << IC_MSUM), ISA_ROW("vmhraddshs", 33, IL_DABC, II_NONE, 1 << IC_MSUM),
	ISA_ROW("vmsumubm", 36, IL_DABC, II_NONE, 1 << IC_MSUM), ISA_ROW("vmsummbm", 37, IL_DABC, II_NONE, 1 << IC_MSUM),
	ISA_ROW("vmsumuhm", 38, IL_DABC, II_NONE, 1 << IC_MSUM), ISA_ROW("vmsumuhs", 39, IL_DABC, II_NONE, 1 << IC_MSUM),
	ISA_ROW("vmsumshm", 40, IL_DABC, II_NONE, 1 << IC_MSUM), ISA_ROW("vmsumshs", 41, IL_DABC, II_NONE, 1 << IC_MSUM),
	ISA_ROW("vmaddfp", 46, IL_DABC, II_NONE, ISA_CF), ISA_ROW("vnmsubfp", 47, IL_DABC, II_NONE, ISA_CF),
	ISA_ROW("vsldoi", 44, IL_SLDOI, II_SH4, ISA_CI),
	// Compares, without and with Rc
	ISA_CMP("vcmpbfp", 966, ISA_CF), ISA_CMP("vcmpeqfp", 198, ISA_CF),
	ISA_CMP("vcmpgefp", 454, ISA_CF), ISA_CMP("vcmpgtfp", 710, ISA_CF),
	ISA_CMP("vcmpequb", 6, ISA_CI), ISA_CMP("vcmpequh", 70, ISA_CI), ISA_CMP("vcmpequw", 134, ISA_CI),
	ISA_CMP("vcmpgtsb", 774, ISA_CI), ISA_CMP("vcmpgtsh", 838, ISA_CI), ISA_CMP("vcmpgtsw", 902, ISA_CI),
	ISA_CMP("vcmpgtub", 518, ISA_CI), ISA_CMP("vcmpgtuh", 582, ISA_CI), ISA_CMP("vcmpgtuw", 646, ISA_CI),
	// Loads and stores
	ISA_MEM("lvebx", 7, IL_LOAD, ISA_CM), ISA_MEM("lvehx", 39, IL_LOAD, ISA_CM),
	ISA_MEM("lvewx", 71, IL_LOAD, ISA_CM), ISA_MEM("lvx", 103, IL_LOAD, ISA_CM),
	ISA_MEM("lvxl", 359, IL_LOAD, ISA_CM),
	ISA_MEM("stvebx", 135, IL_STORE, ISA_CM), ISA_MEM("stvehx", 167, IL_STORE, ISA_CM),
	ISA_MEM("stvewx", 199, IL_STORE, ISA_CM), ISA_MEM("stvx", 231, IL_STORE, ISA_CM),
	ISA_MEM("stvxl", 487, IL_STORE, ISA_CM),
	ISA_MEM("lvsl", 6, IL_LVS, 1 << IC_EA), ISA_MEM("lvsr", 38, IL_LVS, 1 << IC_EA),
	// Data stream hints; dstt, dststt and dssall are T and A bit variants
	{ "dst", NULL, ISA_X(342), IL_DST, II_STRM, 1 << IC_ANY },
	{ "dst", "dstt", ISA_X(342) | 0x02000000, IL_DST, II_STRM, 1 << IC_ANY },
	{ "dstst", NULL, ISA_X(374), IL_DST, II_STRM, 1 << IC_ANY },
	{ "dstst", "dststt", ISA_X(374) | 0x02000000, IL_DST, II_STRM, 1 << IC_ANY },
	{ "dss", NULL, ISA_X(822), IL_DSS, II_STRM, 1 << IC_ANY },
	{ "dss", "dssall", ISA_X(822) | 0x02000000, IL_DSS, II_STRM, 1 << IC_ANY },
	// VSCR
	ISA_ROW("mfvscr", 1540, IL_MFVSCR, II_NONE, 1 << IC_RAND),
	ISA_ROW("mtvscr", 1604, IL_MTVSCR, II_NONE, 1 << IC_RAND),

	// Integer arithmetic: without and with OE and Rc
	ISA_E4("add", ISA_X(266), IL_G_DAB), ISA_E4("addc", ISA_X(10), IL_G_DAB), ISA_E4("adde", ISA_X(138), IL_G_DAB),
	ISA_E4("divw", ISA_X(491), IL_G_DAB), ISA_E4("divwu", ISA_X(459), IL_G_DAB), ISA_E4("mullw", ISA_X(235), IL_G_DAB),
	ISA_E4("subf", ISA_X(40), IL_G_DAB), ISA_E4("subfc", ISA_X(8), IL_G_DAB), ISA_E4("subfe", ISA_X(136), IL_G_DAB),
	ISA_E4("addme", ISA_X(234), IL_G_DA), ISA_E4("addze", ISA_X(202), IL_G_DA), ISA_E4("neg", ISA_X(104), IL_G_DA),
	ISA_E4("subfme", ISA_X(232), IL_G_DA), ISA_E4("subfze", ISA_X(200), IL_G_DA),
	ISA_E2("mulhw", ISA_X(75), IL_G_DAB, II_NONE, ISA_CI), ISA_E2("mulhwu", ISA_X(11), IL_G_DAB, II_NONE, ISA_CI),
	// With an immediate
	ISA_E("addi", NULL, ISA_PO(14), IL_G_DA0I, II_SIMM, ISA_CI, 0),
	ISA_E("addis", NULL, ISA_PO(15), IL_G_DA0I, II_SIMM, ISA_CI, 0),
	ISA_E("addic", NULL, ISA_PO(12), IL_G_DAI, II_SIMM, ISA_CI, 0),
	ISA_E("addic.", NULL, ISA_PO(13), IL_G_DAI, II_SIMM, ISA_CI, 0),
	ISA_E("mulli", NULL, ISA_PO(7), IL_G_DAI, II_SIMM, ISA_CI, 0),
	ISA_E("subfic", NULL, ISA_PO(8), IL_G_DAI, II_SIMM, ISA_CI, 0),
	ISA_E("andi.", NULL, ISA_PO(28), IL_G_ASI, II_SIMM, ISA_CI, 0),
	ISA_E("andis.", NULL, ISA_PO(29), IL_G_ASI, II_SIMM, ISA_CI, 0),
	ISA_E("ori", NULL, ISA_PO(24), IL_G_ASI, II_SIMM, ISA_CI, 0),
	ISA_E("oris", NULL, ISA_PO(25), IL_G_ASI, II_SIMM, ISA_CI, 0),
	ISA_E("xori", NULL, ISA_PO(26), IL_G_ASI, II_SIMM, ISA_CI, 0),
	ISA_E("xoris", NULL, ISA_PO(27), IL_G_ASI, II_SIMM, ISA_CI, 0),
	// Logical, shifts and rotates, without and with Rc
	ISA_E2("and", ISA_X(28), IL_G_ASB, II_NONE, ISA_CI), ISA_E2("andc", ISA_X(60), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("eqv", ISA_X(284), IL_G_ASB, II_NONE, ISA_CI), ISA_E2("nand", ISA_X(476), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("nor", ISA_X(124), IL_G_ASB, II_NONE, ISA_CI), ISA_E2("or", ISA_X(444), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("orc", ISA_X(412), IL_G_ASB, II_NONE, ISA_CI), ISA_E2("xor", ISA_X(316), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("slw", ISA_X(24), IL_G_ASB, II_NONE, ISA_CI), ISA_E2("srw", ISA_X(536), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("sraw", ISA_X(792), IL_G_ASB, II_NONE, ISA_CI),
	ISA_E2("cntlzw", ISA_X(26), IL_G_AS, II_NONE, ISA_CI), ISA_E2("extsb", ISA_X(954), IL_G_AS, II_NONE, ISA_CI),
	ISA_E2("extsh", ISA_X(922), IL_G_AS, II_NONE, ISA_CI),
	ISA_E2("srawi", ISA_X(824), IL_G_ASH, II_SH5, ISA_CI),
	ISA_E2("rlwinm", ISA_PO(21), IL_RLWINM, II_RLW, ISA_CI), ISA_E2("rlwimi", ISA_PO(20), IL_RLWIMI, II_RLW, ISA_CI),
	ISA_E2("rlwnm", ISA_PO(23), IL_RLWNM, II_RLWNM, ISA_CI),
	// Compares
	ISA_E("cmp", NULL, ISA_X(0), IL_CMP, II_NONE, ISA_CI, 0), ISA_E("cmpl", NULL, ISA_X(32), IL_CMP, II_NONE, ISA_CI, 0),
	ISA_E("cmpi", NULL, ISA_PO(11), IL_CMPI, II_SIMM, ISA_CI, 0),
	ISA_E("cmpli", NULL, ISA_PO(10), IL_CMPI, II_SIMM, ISA_CI, 0),
	// Traps: the TO field is in the shape
	ISA_E("tw", NULL, ISA_X(4), IL_TW, II_NONE, ISA_CI, 0),
	ISA_E("twi", NULL, ISA_PO(3), IL_TWI, II_SIMM, ISA_CI, 0),
	// System call: SheepShaver runs it as an illegal instruction
	ISA_E("sc", NULL, ISA_PO(17) | 2, IL_NONE, II_NONE, ISA_CR, 0),
	// CR
	ISA_E("crand", NULL, ISA_XL(257), IL_CRL, II_NONE, ISA_CR, 0), ISA_E("crandc", NULL, ISA_XL(129), IL_CRL, II_NONE, ISA_CR, 0),
	ISA_E("creqv", NULL, ISA_XL(289), IL_CRL, II_NONE, ISA_CR, 0), ISA_E("crnand", NULL, ISA_XL(225), IL_CRL, II_NONE, ISA_CR, 0),
	ISA_E("crnor", NULL, ISA_XL(33), IL_CRL, II_NONE, ISA_CR, 0), ISA_E("cror", NULL, ISA_XL(449), IL_CRL, II_NONE, ISA_CR, 0),
	ISA_E("crorc", NULL, ISA_XL(417), IL_CRL, II_NONE, ISA_CR, 0), ISA_E("crxor", NULL, ISA_XL(193), IL_CRL, II_NONE, ISA_CR, 0),
	ISA_E("mcrf", NULL, ISA_XL(0), IL_MCRF, II_CRFS, ISA_CR, 0),
	ISA_E("mcrxr", NULL, ISA_X(512), IL_MCRXR, II_NONE, ISA_CR, 0),
	ISA_E("mfcr", NULL, ISA_X(19), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mtcrf", NULL, ISA_X(144), IL_MTCRF, II_FXM, ISA_CR, 0),
	// SPRs, the MSR and the time base: one row for each register
	ISA_E("mfmsr", NULL, ISA_X(83), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "xer", ISA_X(339) | ISA_SPRF(1), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "lr", ISA_X(339) | ISA_SPRF(8), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "ctr", ISA_X(339) | ISA_SPRF(9), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "dec", ISA_X(339) | ISA_SPRF(22), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "sdr1", ISA_X(339) | ISA_SPRF(25), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "vrsave", ISA_X(339) | ISA_SPRF(256), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "sprg0", ISA_X(339) | ISA_SPRF(272), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "pvr", ISA_X(339) | ISA_SPRF(287), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mfspr", "hid0", ISA_X(339) | ISA_SPRF(1008), IL_GD, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "xer", ISA_X(467) | ISA_SPRF(1), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "lr", ISA_X(467) | ISA_SPRF(8), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "ctr", ISA_X(467) | ISA_SPRF(9), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "dec", ISA_X(467) | ISA_SPRF(22), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "vrsave", ISA_X(467) | ISA_SPRF(256), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mtspr", "sprg0", ISA_X(467) | ISA_SPRF(272), IL_MTSPR, II_NONE, ISA_CR, 0),
	ISA_E("mftb", "tbl", ISA_X(371) | ISA_SPRF(268), IL_MFTB, II_NONE, ISA_CR, 0),
	ISA_E("mftb", "tbu", ISA_X(371) | ISA_SPRF(269), IL_MFTB, II_NONE, ISA_CR, 0),
	// FPSCR
	ISA_E2("mffs", ISA_XF(583), IL_MFFS, II_NONE, ISA_CR), ISA_E2("mtfsf", ISA_XF(711), IL_MTFSF, II_FM, ISA_CR),
	ISA_E2("mtfsfi", ISA_XF(134), IL_MTFSFI, II_FSFI, ISA_CR),
	ISA_E2("mtfsb0", ISA_XF(70), IL_MTFSB, II_FSB, ISA_CR), ISA_E2("mtfsb1", ISA_XF(38), IL_MTFSB, II_FSB, ISA_CR),
	ISA_E("mcrfs", NULL, ISA_XF(64), IL_MCRFS, II_CRFS, ISA_CR, 0),
	// Floating point, without and with Rc
	ISA_E2("fadd", ISA_XF(21), IL_F_DAB, II_NONE, ISA_CF), ISA_E2("fadds", ISA_AS(21), IL_F_DAB, II_NONE, ISA_CF),
	ISA_E2("fsub", ISA_XF(20), IL_F_DAB, II_NONE, ISA_CF), ISA_E2("fsubs", ISA_AS(20), IL_F_DAB, II_NONE, ISA_CF),
	ISA_E2("fdiv", ISA_XF(18), IL_F_DAB, II_NONE, ISA_CF), ISA_E2("fdivs", ISA_AS(18), IL_F_DAB, II_NONE, ISA_CF),
	ISA_E2("fmul", ISA_XF(25), IL_F_DAC, II_NONE, ISA_CF), ISA_E2("fmuls", ISA_AS(25), IL_F_DAC, II_NONE, ISA_CF),
	ISA_E2("fmadd", ISA_XF(29), IL_F_DACB, II_NONE, ISA_CF), ISA_E2("fmadds", ISA_AS(29), IL_F_DACB, II_NONE, ISA_CF),
	ISA_E2("fmsub", ISA_XF(28), IL_F_DACB, II_NONE, ISA_CF), ISA_E2("fmsubs", ISA_AS(28), IL_F_DACB, II_NONE, ISA_CF),
	ISA_E2("fnmadd", ISA_XF(31), IL_F_DACB, II_NONE, ISA_CF), ISA_E2("fnmadds", ISA_AS(31), IL_F_DACB, II_NONE, ISA_CF),
	ISA_E2("fnmsub", ISA_XF(30), IL_F_DACB, II_NONE, ISA_CF), ISA_E2("fnmsubs", ISA_AS(30), IL_F_DACB, II_NONE, ISA_CF),
	ISA_E2("fsel", ISA_XF(23), IL_F_DACB, II_NONE, ISA_CF),
	ISA_E2("fabs", ISA_XF(264), IL_F_DB, II_NONE, ISA_CF), ISA_E2("fmr", ISA_XF(72), IL_F_DB, II_NONE, ISA_CF),
	ISA_E2("fnabs", ISA_XF(136), IL_F_DB, II_NONE, ISA_CF), ISA_E2("fneg", ISA_XF(40), IL_F_DB, II_NONE, ISA_CF),
	ISA_E2("frsp", ISA_XF(12), IL_F_DB, II_NONE, ISA_CF), ISA_E2("fctiw", ISA_XF(14), IL_F_DB, II_NONE, ISA_CF),
	ISA_E2("fctiwz", ISA_XF(15), IL_F_DB, II_NONE, ISA_CF), ISA_E2("fres", ISA_AS(24), IL_F_DB, II_NONE, ISA_CF),
	ISA_E2("frsqrte", ISA_XF(26), IL_F_DB, II_NONE, ISA_CF),
	ISA_E("fcmpu", NULL, ISA_XF(0), IL_F_CMP, II_NONE, ISA_CF, 0),
	ISA_E("fcmpo", NULL, ISA_XF(32), IL_F_CMP, II_NONE, ISA_CF, 0),
	// Integer loads and stores
	ISA_E("lbz", NULL, ISA_PO(34), IL_LD, II_DISP, ISA_CM, 1), ISA_E("lhz", NULL, ISA_PO(40), IL_LD, II_DISP, ISA_CM, 2),
	ISA_E("lha", NULL, ISA_PO(42), IL_LD, II_DISP, ISA_CM, 2), ISA_E("lwz", NULL, ISA_PO(32), IL_LD, II_DISP, ISA_CM, 4),
	ISA_E("lbzu", NULL, ISA_PO(35), IL_LDU, II_DISP, ISA_CM, 1), ISA_E("lhzu", NULL, ISA_PO(41), IL_LDU, II_DISP, ISA_CM, 2),
	ISA_E("lhau", NULL, ISA_PO(43), IL_LDU, II_DISP, ISA_CM, 2), ISA_E("lwzu", NULL, ISA_PO(33), IL_LDU, II_DISP, ISA_CM, 4),
	ISA_E("lbzx", NULL, ISA_X(87), IL_LDX, II_NONE, ISA_CM, 1), ISA_E("lhzx", NULL, ISA_X(279), IL_LDX, II_NONE, ISA_CM, 2),
	ISA_E("lhax", NULL, ISA_X(343), IL_LDX, II_NONE, ISA_CM, 2), ISA_E("lwzx", NULL, ISA_X(23), IL_LDX, II_NONE, ISA_CM, 4),
	ISA_E("lhbrx", NULL, ISA_X(790), IL_LDX, II_NONE, ISA_CM, 2), ISA_E("lwbrx", NULL, ISA_X(534), IL_LDX, II_NONE, ISA_CM, 4),
	ISA_E("lbzux", NULL, ISA_X(119), IL_LDUX, II_NONE, ISA_CM, 1), ISA_E("lhzux", NULL, ISA_X(311), IL_LDUX, II_NONE, ISA_CM, 2),
	ISA_E("lhaux", NULL, ISA_X(375), IL_LDUX, II_NONE, ISA_CM, 2), ISA_E("lwzux", NULL, ISA_X(55), IL_LDUX, II_NONE, ISA_CM, 4),
	ISA_E("stb", NULL, ISA_PO(38), IL_ST, II_DISP, ISA_CM, 1), ISA_E("sth", NULL, ISA_PO(44), IL_ST, II_DISP, ISA_CM, 2),
	ISA_E("stw", NULL, ISA_PO(36), IL_ST, II_DISP, ISA_CM, 4),
	ISA_E("stbu", NULL, ISA_PO(39), IL_STU, II_DISP, ISA_CM, 1), ISA_E("sthu", NULL, ISA_PO(45), IL_STU, II_DISP, ISA_CM, 2),
	ISA_E("stwu", NULL, ISA_PO(37), IL_STU, II_DISP, ISA_CM, 4),
	ISA_E("stbx", NULL, ISA_X(215), IL_STX, II_NONE, ISA_CM, 1), ISA_E("sthx", NULL, ISA_X(407), IL_STX, II_NONE, ISA_CM, 2),
	ISA_E("stwx", NULL, ISA_X(151), IL_STX, II_NONE, ISA_CM, 4), ISA_E("sthbrx", NULL, ISA_X(918), IL_STX, II_NONE, ISA_CM, 2),
	ISA_E("stwbrx", NULL, ISA_X(662), IL_STX, II_NONE, ISA_CM, 4),
	ISA_E("stbux", NULL, ISA_X(247), IL_STUX, II_NONE, ISA_CM, 1), ISA_E("sthux", NULL, ISA_X(439), IL_STUX, II_NONE, ISA_CM, 2),
	ISA_E("stwux", NULL, ISA_X(183), IL_STUX, II_NONE, ISA_CM, 4),
	ISA_E("lmw", NULL, ISA_PO(46), IL_LMW, II_DISP, ISA_CM, 0), ISA_E("stmw", NULL, ISA_PO(47), IL_STMW, II_DISP, ISA_CM, 0),
	ISA_E("lswi", NULL, ISA_X(597), IL_LSWI, II_NB, ISA_CM, 0), ISA_E("stswi", NULL, ISA_X(725), IL_STSWI, II_NB, ISA_CM, 0),
	ISA_E("lswx", NULL, ISA_X(533), IL_LSWX, II_NONE, ISA_CM, 0), ISA_E("stswx", NULL, ISA_X(661), IL_STSWX, II_NONE, ISA_CM, 0),
	ISA_E("lwarx", NULL, ISA_X(20), IL_LWARX, II_NONE, ISA_CM, 4),
	ISA_E("stwcx.", NULL, ISA_X(150) | 1, IL_STWCX, II_NONE, ISA_CM, 4),
	ISA_E("eciwx", NULL, ISA_X(310), IL_ECIWX, II_NONE, ISA_CM, 4),
	ISA_E("ecowx", NULL, ISA_X(438), IL_STX, II_NONE, ISA_CM, 4),
	// FP loads and stores
	ISA_E("lfs", NULL, ISA_PO(48), IL_FLD, II_DISP, ISA_CM, 4), ISA_E("lfd", NULL, ISA_PO(50), IL_FLD, II_DISP, ISA_CM, 8),
	ISA_E("lfsu", NULL, ISA_PO(49), IL_FLDU, II_DISP, ISA_CM, 4), ISA_E("lfdu", NULL, ISA_PO(51), IL_FLDU, II_DISP, ISA_CM, 8),
	ISA_E("lfsx", NULL, ISA_X(535), IL_FLDX, II_NONE, ISA_CM, 4), ISA_E("lfdx", NULL, ISA_X(599), IL_FLDX, II_NONE, ISA_CM, 8),
	ISA_E("lfsux", NULL, ISA_X(567), IL_FLDUX, II_NONE, ISA_CM, 4), ISA_E("lfdux", NULL, ISA_X(631), IL_FLDUX, II_NONE, ISA_CM, 8),
	ISA_E("stfs", NULL, ISA_PO(52), IL_FST, II_DISP, ISA_CM, 4), ISA_E("stfd", NULL, ISA_PO(54), IL_FST, II_DISP, ISA_CM, 8),
	ISA_E("stfsu", NULL, ISA_PO(53), IL_FSTU, II_DISP, ISA_CM, 4), ISA_E("stfdu", NULL, ISA_PO(55), IL_FSTU, II_DISP, ISA_CM, 8),
	ISA_E("stfsx", NULL, ISA_X(663), IL_FSTX, II_NONE, ISA_CM, 4), ISA_E("stfdx", NULL, ISA_X(727), IL_FSTX, II_NONE, ISA_CM, 8),
	ISA_E("stfiwx", NULL, ISA_X(983), IL_FSTX, II_NONE, ISA_CM, 4),
	ISA_E("stfsux", NULL, ISA_X(695), IL_FSTUX, II_NONE, ISA_CM, 4), ISA_E("stfdux", NULL, ISA_X(759), IL_FSTUX, II_NONE, ISA_CM, 8),
	// Cache lines; only dcbz changes anything here
	ISA_E("dcbz", NULL, ISA_X(1014), IL_CACHE, II_NONE, ISA_CM, 32),
	ISA_E("dcba", NULL, ISA_X(758), IL_CACHE, II_NONE, ISA_CR, 32), ISA_E("dcbf", NULL, ISA_X(86), IL_CACHE, II_NONE, ISA_CR, 32),
	ISA_E("dcbi", NULL, ISA_X(470), IL_CACHE, II_NONE, ISA_CR, 32), ISA_E("dcbst", NULL, ISA_X(54), IL_CACHE, II_NONE, ISA_CR, 32),
	ISA_E("dcbt", NULL, ISA_X(278), IL_CACHE, II_NONE, ISA_CR, 32),
	ISA_E("dcbtst", NULL, ISA_X(246), IL_CACHE, II_NONE, ISA_CR, 32),
	ISA_E("icbi", NULL, ISA_X(982), IL_CACHE, II_NONE, ISA_CR, 32),
	ISA_E("eieio", NULL, ISA_X(854), IL_NONE, II_NONE, ISA_CR, 0), ISA_E("sync", NULL, ISA_X(598), IL_NONE, II_NONE, ISA_CR, 0),
	ISA_E("isync", NULL, ISA_XL(150), IL_NONE, II_NONE, ISA_CR, 0),
	// Branches: AA and LK variants
	ISA_E("b", NULL, ISA_PO(18), IL_B, II_BRL, ISA_CR, 0), ISA_E("b", "l", ISA_PO(18) | 1, IL_B, II_BRL, ISA_CR, 0),
	ISA_E("b", "a", ISA_PO(18) | 2, IL_B, II_BRA, ISA_CR, 0), ISA_E("b", "la", ISA_PO(18) | 3, IL_B, II_BRA, ISA_CR, 0),
	ISA_E("bc", NULL, ISA_PO(16), IL_BC, II_BCR, ISA_CR, 0), ISA_E("bc", "l", ISA_PO(16) | 1, IL_BC, II_BCR, ISA_CR, 0),
	ISA_E("bc", "a", ISA_PO(16) | 2, IL_BC, II_BCA, ISA_CR, 0), ISA_E("bc", "la", ISA_PO(16) | 3, IL_BC, II_BCA, ISA_CR, 0),
	ISA_E("bclr", NULL, ISA_XL(16), IL_BCLR, II_BO13, ISA_CR, 0),
	ISA_E("bclr", "l", ISA_XL(16) | 1, IL_BCLR, II_BO13, ISA_CR, 0),
	ISA_E("bcctr", NULL, ISA_XL(528), IL_BCCTR, II_BO7, ISA_CR, 0),
	ISA_E("bcctr", "l", ISA_XL(528) | 1, IL_BCCTR, II_BO7, ISA_CR, 0),
};

#undef ISA_ROW
#undef ISA_INT
#undef ISA_FP
#undef ISA_CMP
#undef ISA_MEM
#undef ISA_E
#undef ISA_E2
#undef ISA_E4

// Decode-table entries with no row, and why
static const struct { const char *name, *reason; } isa_exclusions[] = {
	{ "invalid", "not an instruction: the decoder's entry for unknown opcodes" },
	{ "sheep", "the emulator's own opcode; its EXEC_RETURN form ends every routine here" },
};

// The roles of the integer and FP rows' operand fields
enum {
	FR_NO,			// Not a register, or not there
	FR_GS,			// A GPR read
	FR_GD,			// A GPR written
	FR_GSD,			// A GPR read and written
	FR_GS0,			// rA|0, a value
	FR_GA0,			// rA|0, an address
	FR_GAU,			// rA, an address, written with the effective address
	FR_GX,			// rB, an address
	FR_GR,			// The first GPR of a range written
	FR_GRS,			// The first GPR of a range read
	FR_FS,			// An FPR read
	FR_FD			// An FPR written
};

// How they reach memory
enum { MK_NONE, MK_D, MK_X, MK_MULT, MK_STRI, MK_STRX };

// For each layout from IL_EXT_FIRST: the roles of the fields d, a, b
// and c, then MK_*
static const uint8 isa_roles[IL_COUNT - IL_EXT_FIRST][5] = {
	{ FR_GD, FR_GS, FR_GS, FR_NO, MK_NONE },		// G_DAB
	{ FR_GD, FR_GS, FR_NO, FR_NO, MK_NONE },		// G_DA
	{ FR_GD, FR_GS, FR_NO, FR_NO, MK_NONE },		// G_DAI
	{ FR_GD, FR_GS0, FR_NO, FR_NO, MK_NONE },		// G_DA0I
	{ FR_GS, FR_GD, FR_GS, FR_NO, MK_NONE },		// G_ASB
	{ FR_GS, FR_GD, FR_NO, FR_NO, MK_NONE },		// G_AS
	{ FR_GS, FR_GD, FR_NO, FR_NO, MK_NONE },		// G_ASH
	{ FR_GS, FR_GD, FR_NO, FR_NO, MK_NONE },		// G_ASI
	{ FR_GS, FR_GD, FR_NO, FR_NO, MK_NONE },		// RLWINM
	{ FR_GS, FR_GSD, FR_NO, FR_NO, MK_NONE },		// RLWIMI
	{ FR_GS, FR_GD, FR_GS, FR_NO, MK_NONE },		// RLWNM
	{ FR_NO, FR_GS, FR_GS, FR_NO, MK_NONE },		// CMP
	{ FR_NO, FR_GS, FR_NO, FR_NO, MK_NONE },		// CMPI
	{ FR_NO, FR_GS, FR_GS, FR_NO, MK_NONE },		// TW
	{ FR_NO, FR_GS, FR_NO, FR_NO, MK_NONE },		// TWI
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// CRL
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// MCRF
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// MCRXR
	{ FR_GD, FR_NO, FR_NO, FR_NO, MK_NONE },		// GD
	{ FR_GD, FR_NO, FR_NO, FR_NO, MK_NONE },		// MFTB
	{ FR_GS, FR_NO, FR_NO, FR_NO, MK_NONE },		// MTCRF
	{ FR_GS, FR_NO, FR_NO, FR_NO, MK_NONE },		// MTSPR
	{ FR_FD, FR_NO, FR_NO, FR_NO, MK_NONE },		// MFFS
	{ FR_NO, FR_NO, FR_FS, FR_NO, MK_NONE },		// MTFSF
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// MTFSFI
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// MTFSB
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// MCRFS
	{ FR_FD, FR_FS, FR_FS, FR_NO, MK_NONE },		// F_DAB
	{ FR_FD, FR_FS, FR_NO, FR_FS, MK_NONE },		// F_DAC
	{ FR_FD, FR_FS, FR_FS, FR_FS, MK_NONE },		// F_DACB
	{ FR_FD, FR_NO, FR_FS, FR_NO, MK_NONE },		// F_DB
	{ FR_NO, FR_FS, FR_FS, FR_NO, MK_NONE },		// F_CMP
	{ FR_GD, FR_GA0, FR_NO, FR_NO, MK_D },			// LD
	{ FR_GD, FR_GAU, FR_NO, FR_NO, MK_D },			// LDU
	{ FR_GD, FR_GA0, FR_GX, FR_NO, MK_X },			// LDX
	{ FR_GD, FR_GAU, FR_GX, FR_NO, MK_X },			// LDUX
	{ FR_GS, FR_GA0, FR_NO, FR_NO, MK_D },			// ST
	{ FR_GS, FR_GAU, FR_NO, FR_NO, MK_D },			// STU
	{ FR_GS, FR_GA0, FR_GX, FR_NO, MK_X },			// STX
	{ FR_GS, FR_GAU, FR_GX, FR_NO, MK_X },			// STUX
	{ FR_FD, FR_GA0, FR_NO, FR_NO, MK_D },			// FLD
	{ FR_FD, FR_GAU, FR_NO, FR_NO, MK_D },			// FLDU
	{ FR_FD, FR_GA0, FR_GX, FR_NO, MK_X },			// FLDX
	{ FR_FD, FR_GAU, FR_GX, FR_NO, MK_X },			// FLDUX
	{ FR_FS, FR_GA0, FR_NO, FR_NO, MK_D },			// FST
	{ FR_FS, FR_GAU, FR_NO, FR_NO, MK_D },			// FSTU
	{ FR_FS, FR_GA0, FR_GX, FR_NO, MK_X },			// FSTX
	{ FR_FS, FR_GAU, FR_GX, FR_NO, MK_X },			// FSTUX
	{ FR_GD, FR_GA0, FR_GX, FR_NO, MK_X },			// LWARX
	{ FR_GS, FR_GA0, FR_GX, FR_NO, MK_X },			// STWCX
	{ FR_GD, FR_GA0, FR_GX, FR_NO, MK_X },			// ECIWX
	{ FR_GR, FR_GA0, FR_NO, FR_NO, MK_MULT },		// LMW
	{ FR_GRS, FR_GA0, FR_NO, FR_NO, MK_MULT },		// STMW
	{ FR_GR, FR_GA0, FR_NO, FR_NO, MK_STRI },		// LSWI
	{ FR_GRS, FR_GA0, FR_NO, FR_NO, MK_STRI },		// STSWI
	{ FR_GR, FR_GA0, FR_GX, FR_NO, MK_STRX },		// LSWX
	{ FR_GRS, FR_GA0, FR_GX, FR_NO, MK_STRX },		// STSWX
	{ FR_NO, FR_GA0, FR_GX, FR_NO, MK_X },			// CACHE
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// NONE
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// B
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// BC
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// BCLR
	{ FR_NO, FR_NO, FR_NO, FR_NO, MK_NONE },		// BCCTR
};

static inline bool isa_ext(const isa_row &r) { return r.layout >= IL_EXT_FIRST; }
static inline const uint8 *isa_role(const isa_row &r) { return isa_roles[r.layout - IL_EXT_FIRST]; }
static inline bool isa_branch(const isa_row &r) { return r.layout >= IL_B && r.layout <= IL_BCCTR; }
static inline bool isa_fp_load(const isa_row &r) { return r.layout >= IL_FLD && r.layout <= IL_FLDUX; }
static inline bool isa_fp_store(const isa_row &r) { return r.layout >= IL_FST && r.layout <= IL_FSTUX; }

// Register shapes: VR numbers (GPR numbers for rA and rB), -1 for none.
// In the integer and FP rows, the numbers that go in the fields d, a, b
// and c, as isa_roles says (a CR field n is 4n, as crfD is written).
// r29 is kept for the long routine.
struct isa_shape { const char *name; int d, a, b, c; };
static const isa_shape isa_shapes_dab[] = {
	{ "distinct", 5, 3, 4, -1 }, { "hi", 31, 0, 30, -1 }, { "d=a", 3, 3, 4, -1 },
	{ "d=b", 4, 3, 4, -1 }, { "a=b", 5, 3, 3, -1 }, { "d=a=b", 3, 3, 3, -1 },
};
static const isa_shape isa_shapes_db[] = {
	{ "distinct", 5, -1, 4, -1 }, { "hi", 31, -1, 30, -1 }, { "d=b", 4, -1, 4, -1 },
};
static const isa_shape isa_shapes_dabc[] = {
	{ "distinct", 5, 3, 4, 6 }, { "hi", 31, 0, 30, 17 }, { "d=a", 3, 3, 4, 6 }, { "d=b", 4, 3, 4, 6 },
	{ "d=c", 6, 3, 4, 6 }, { "a=b", 5, 3, 3, 6 }, { "d=a=b", 3, 3, 3, 6 }, { "a=b=c", 5, 3, 3, 3 },
	{ "d=a=b=c", 3, 3, 3, 3 },
};
static const isa_shape isa_shapes_d[] = { { "distinct", 5, -1, -1, -1 }, { "hi", 31, -1, -1, -1 } };
static const isa_shape isa_shapes_b[] = { { "distinct", -1, -1, 4, -1 }, { "hi", -1, -1, 30, -1 } };
static const isa_shape isa_shapes_mem[] = {
	{ "distinct", 5, 3, 4, -1 }, { "hi", 31, 31, 30, -1 }, { "a=0", 5, 0, 4, -1 },
};
static const isa_shape isa_shapes_dst[] = { { "distinct", -1, 3, 4, -1 }, { "hi", -1, 31, 30, -1 } };
static const isa_shape isa_shapes_none[] = { { "-", -1, -1, -1, -1 } };
// The integer and FP rows'
static const isa_shape isa_shapes_da[] = {
	{ "distinct", 5, 3, -1, -1 }, { "hi", 31, 0, -1, -1 }, { "d=a", 3, 3, -1, -1 },
};
static const isa_shape isa_shapes_da0[] = {
	{ "distinct", 5, 3, -1, -1 }, { "hi", 31, 30, -1, -1 }, { "d=a", 3, 3, -1, -1 }, { "a=0", 5, 0, -1, -1 },
};
static const isa_shape isa_shapes_cmp[] = {
	{ "cr0", 0, 3, 4, -1 }, { "cr7", 28, 31, 0, -1 }, { "cr3,a=b", 12, 5, 5, -1 }, { "cr1", 4, 30, 28, -1 },
};
static const isa_shape isa_shapes_cmpi[] = { { "cr0", 0, 3, -1, -1 }, { "cr7", 28, 31, -1, -1 }, { "cr5", 20, 0, -1, -1 } };
// The traps': d is the TO field, its bits lt, gt, eq, ltu, gtu
static const isa_shape isa_shapes_tw[] = {
	{ "0", 0, 3, 4, -1 }, { "lt", 16, 3, 4, -1 }, { "gt", 8, 3, 4, -1 }, { "eq", 4, 3, 4, -1 },
	{ "eq,a=b", 4, 5, 5, -1 }, { "ltu", 2, 3, 4, -1 }, { "gtu", 1, 3, 4, -1 }, { "ne", 24, 3, 4, -1 },
	{ "ne,a=b", 24, 5, 5, -1 }, { "le,hi", 20, 31, 30, -1 }, { "ge,r0", 12, 0, 31, -1 }, { "leu", 6, 3, 4, -1 },
	{ "geu,a=b", 5, 6, 6, -1 }, { "31", 31, 3, 4, -1 },
};
static const isa_shape isa_shapes_twi[] = {
	{ "0", 0, 3, -1, -1 }, { "lt", 16, 3, -1, -1 }, { "gt", 8, 3, -1, -1 }, { "eq", 4, 3, -1, -1 },
	{ "ltu", 2, 3, -1, -1 }, { "gtu", 1, 3, -1, -1 }, { "ne", 24, 3, -1, -1 }, { "le,hi", 20, 31, -1, -1 },
	{ "ge,r0", 12, 0, -1, -1 }, { "leu", 6, 3, -1, -1 }, { "geu", 5, 3, -1, -1 }, { "31", 31, 3, -1, -1 },
};
static const isa_shape isa_shapes_crl[] = {
	{ "distinct", 1, 6, 13, -1 }, { "hi", 31, 0, 30, -1 }, { "d=a", 6, 6, 13, -1 }, { "d=b", 13, 6, 13, -1 },
	{ "a=b", 2, 9, 9, -1 }, { "d=a=b", 9, 9, 9, -1 }, { "cr0", 0, 1, 3, -1 },
};
static const isa_shape isa_shapes_crf[] = { { "cr0", 0, -1, -1, -1 }, { "cr7", 28, -1, -1, -1 }, { "cr3", 12, -1, -1, -1 } };
static const isa_shape isa_shapes_reg[] = { { "5", 5, -1, -1, -1 }, { "31", 31, -1, -1, -1 }, { "0", 0, -1, -1, -1 } };
static const isa_shape isa_shapes_dac[] = {
	{ "distinct", 5, 3, -1, 6 }, { "hi", 31, 0, -1, 30 }, { "d=a", 3, 3, -1, 6 }, { "d=c", 6, 3, -1, 6 },
	{ "a=c", 5, 3, -1, 3 }, { "d=a=c", 3, 3, -1, 3 },
};
static const isa_shape isa_shapes_ld[] = {
	{ "distinct", 5, 3, -1, -1 }, { "hi", 31, 30, -1, -1 }, { "d=a", 3, 3, -1, -1 }, { "a=0", 5, 0, -1, -1 },
};
static const isa_shape isa_shapes_st[] = { { "distinct", 5, 3, -1, -1 }, { "hi", 31, 30, -1, -1 }, { "a=0", 5, 0, -1, -1 } };
static const isa_shape isa_shapes_upd[] = { { "distinct", 5, 3, -1, -1 }, { "hi", 31, 30, -1, -1 } };
static const isa_shape isa_shapes_ldx[] = {
	{ "distinct", 5, 3, 4, -1 }, { "hi", 31, 30, 28, -1 }, { "d=a", 3, 3, 4, -1 }, { "d=b", 4, 3, 4, -1 },
	{ "a=0", 5, 0, 4, -1 },
};
static const isa_shape isa_shapes_stx[] = { { "distinct", 5, 3, 4, -1 }, { "hi", 31, 30, 28, -1 }, { "a=0", 5, 0, 4, -1 } };
static const isa_shape isa_shapes_ldux[] = { { "distinct", 5, 3, 4, -1 }, { "hi", 31, 30, 28, -1 }, { "d=b", 4, 3, 4, -1 } };
static const isa_shape isa_shapes_stux[] = { { "distinct", 5, 3, 4, -1 }, { "hi", 31, 30, 28, -1 } };
static const isa_shape isa_shapes_mult[] = {
	{ "r26", 26, 3, -1, -1 }, { "r31", 31, 30, -1, -1 }, { "r8", 8, 3, -1, -1 }, { "a=0", 8, 0, -1, -1 },
};
static const isa_shape isa_shapes_stri[] = { { "r5", 5, 3, -1, -1 }, { "wrap", 30, 10, -1, -1 }, { "a=0", 5, 0, -1, -1 } };
static const isa_shape isa_shapes_strx[] = { { "r5", 5, 3, 4, -1 }, { "wrap", 30, 10, 11, -1 }, { "a=0", 5, 0, 4, -1 } };
static const isa_shape isa_shapes_cache[] = { { "distinct", -1, 3, 4, -1 }, { "hi", -1, 30, 28, -1 }, { "a=0", -1, 0, 4, -1 } };
static const isa_shape isa_shapes_bi[] = {
	{ "bi0", -1, 0, -1, -1 }, { "bi2", -1, 2, -1, -1 }, { "bi3", -1, 3, -1, -1 }, { "bi6", -1, 6, -1, -1 },
	{ "bi13", -1, 13, -1, -1 }, { "bi31", -1, 31, -1, -1 },
};

#define ISA_N(a) ((int)(sizeof(a) / sizeof(a[0])))

static const isa_shape *isa_layout_shapes(int layout, int *n)
{
#define ISA_SH(a) *n = ISA_N(a); return a
	switch (layout) {
	case IL_DAB: case IL_SLDOI: case IL_G_DAB: case IL_G_ASB: case IL_RLWNM: case IL_F_DAB: ISA_SH(isa_shapes_dab);
	case IL_DB: case IL_DUB: case IL_F_DB: ISA_SH(isa_shapes_db);
	case IL_DABC: case IL_F_DACB: ISA_SH(isa_shapes_dabc);
	case IL_DSI: case IL_MFVSCR: ISA_SH(isa_shapes_d);
	case IL_MTVSCR: case IL_MTFSF: ISA_SH(isa_shapes_b);
	case IL_LOAD: case IL_STORE: case IL_LVS: ISA_SH(isa_shapes_mem);
	case IL_DST: ISA_SH(isa_shapes_dst);
	case IL_G_DA: case IL_G_DAI: case IL_G_AS: case IL_G_ASH: case IL_G_ASI: case IL_RLWINM: case IL_RLWIMI:
		ISA_SH(isa_shapes_da);
	case IL_G_DA0I: ISA_SH(isa_shapes_da0);
	case IL_CMP: case IL_F_CMP: ISA_SH(isa_shapes_cmp);
	case IL_CMPI: ISA_SH(isa_shapes_cmpi);
	case IL_TW: ISA_SH(isa_shapes_tw);
	case IL_TWI: ISA_SH(isa_shapes_twi);
	case IL_CRL: ISA_SH(isa_shapes_crl);
	case IL_MCRF: case IL_MCRXR: case IL_MCRFS: ISA_SH(isa_shapes_crf);
	case IL_GD: case IL_MFTB: case IL_MTCRF: case IL_MTSPR: case IL_MFFS: ISA_SH(isa_shapes_reg);
	case IL_F_DAC: ISA_SH(isa_shapes_dac);
	case IL_LD: ISA_SH(isa_shapes_ld);
	case IL_ST: case IL_FLD: case IL_FST: ISA_SH(isa_shapes_st);
	case IL_LDU: case IL_STU: case IL_FLDU: case IL_FSTU: ISA_SH(isa_shapes_upd);
	case IL_LDX: case IL_LWARX: ISA_SH(isa_shapes_ldx);
	case IL_STX: case IL_FLDX: case IL_FSTX: case IL_STWCX: case IL_ECIWX: ISA_SH(isa_shapes_stx);
	case IL_LDUX: ISA_SH(isa_shapes_ldux);
	case IL_STUX: case IL_FLDUX: case IL_FSTUX: ISA_SH(isa_shapes_stux);
	case IL_LMW: case IL_STMW: ISA_SH(isa_shapes_mult);
	case IL_LSWI: case IL_STSWI: ISA_SH(isa_shapes_stri);
	case IL_LSWX: case IL_STSWX: ISA_SH(isa_shapes_strx);
	case IL_CACHE: ISA_SH(isa_shapes_cache);
	case IL_BC: case IL_BCLR: case IL_BCCTR: ISA_SH(isa_shapes_bi);
	default: ISA_SH(isa_shapes_none);
	}
#undef ISA_SH
}

// The immediates of the integer and FP rows (isa_edge16 is also a lane
// value of the AltiVec rows)
static const uint32 isa_edge16[] = {
	0x0000, 0x0001, 0x0002, 0x007f, 0x0080, 0x00ff, 0x0100, 0x7ffe, 0x7fff, 0x8000, 0x8001, 0xfffe, 0xffff
};
static const uint32 isa_disp[] = { 0, 1, 3, 4, 0x7fff, 0x7ffc, 0x8000, 0xfffc, 0xffff, 0x0100 };
// With rA = 0: offsets in the low window, which crosses a page at 0x200
static const uint32 isa_low[] = { 0x40, 0x100, 0x1fc, 0x1fd, 0x1fe, 0x1ff, 0x200, 0x201, 0x202, 0x3f8 };
static const uint8 isa_rlw[][3] = {
	{ 0, 0, 31 }, { 0, 16, 31 }, { 0, 0, 15 }, { 1, 0, 30 }, { 31, 1, 31 }, { 8, 24, 31 }, { 16, 0, 15 },
	{ 16, 16, 31 }, { 24, 0, 7 }, { 4, 28, 3 }, { 0, 31, 0 }, { 5, 10, 10 }, { 31, 0, 0 }, { 1, 31, 31 },
	{ 13, 7, 22 }, { 0, 1, 0 }, { 3, 0, 28 }, { 29, 3, 31 }, { 2, 0, 29 }, { 27, 5, 31 }, { 16, 8, 23 },
	{ 0, 0, 0 }, { 0, 31, 31 }, { 9, 12, 4 },
};
static const uint8 isa_rlwnm[][2] = {
	{ 0, 31 }, { 0, 15 }, { 16, 31 }, { 24, 31 }, { 0, 0 }, { 31, 31 }, { 31, 0 }, { 4, 27 }, { 28, 3 }, { 8, 23 },
};
static const uint8 isa_fxm[] = { 0, 1, 0x80, 0xff, 0x0f, 0xf0, 0x55, 0xaa, 0x81, 0x18, 0x40, 0x02 };
static const uint8 isa_fsfi[][2] = {
	{ 0, 0 }, { 0, 0xf }, { 0, 8 }, { 1, 5 }, { 2, 0xa }, { 3, 0xf }, { 4, 0 }, { 5, 3 }, { 6, 0xc }, { 7, 0 },
	{ 7, 1 }, { 7, 3 },
};
static const uint8 isa_nb[] = { 0, 1, 2, 3, 4, 5, 7, 8, 13, 16, 31 };
static const uint8 isa_bo13[] = { 0, 1, 2, 3, 4, 6, 8, 10, 12, 13, 16, 18, 20 };
static const uint8 isa_bo7[] = { 4, 5, 12, 13, 20, 21, 28 };

static int isa_imm_count(int imm)
{
	switch (imm) {
	case II_U2: case II_STRM: return 4;
	case II_U3: case II_CRFS: return 8;
	case II_U4: case II_SH4: return 16;
	case II_U5: case II_S5: case II_SH5: case II_FSB: return 32;
	case II_SIMM: return ISA_N(isa_edge16);
	case II_DISP: return ISA_N(isa_disp);
	case II_RLW: return ISA_N(isa_rlw);
	case II_RLWNM: return ISA_N(isa_rlwnm);
	case II_FXM: case II_FM: return ISA_N(isa_fxm);
	case II_FSFI: return ISA_N(isa_fsfi);
	case II_NB: return ISA_N(isa_nb);
	case II_BRL: return 2;
	case II_BCR: return 2 * ISA_N(isa_bo13);
	case II_BCA: case II_BO13: return ISA_N(isa_bo13);
	case II_BO7: return ISA_N(isa_bo7);
	default: return 1;
	}
}

// The bytes an integer or FP row's instruction reaches (xer for the
// count of lswx and stswx)
static uint32 isa_mem_size(const isa_row &r, const isa_shape &s, int imm, uint32 xer)
{
	switch (isa_role(r)[4]) {
	case MK_MULT: return 4 * (32 - s.d);
	case MK_STRI: return isa_nb[imm] ? isa_nb[imm] : 32;
	case MK_STRX: return xer & 0x7f;
	default: return r.size;
	}
}

// lwarx, stwcx., lmw and stmw get word-aligned addresses
static bool isa_align4(const isa_row &r)
{
	return r.layout == IL_LWARX || r.layout == IL_STWCX || r.layout == IL_LMW || r.layout == IL_STMW;
}

// With rA = 0, the offset in the low window of a D-form access
static uint32 isa_low_off(const isa_row &r, const isa_shape &s, int imm)
{
	const uint32 size = isa_mem_size(r, s, imm, 0);
	uint32 e = isa_low[imm];
	if (e > ISA_WIN_SIZE - size)
		e = ISA_WIN_SIZE - size;
	if (isa_align4(r))
		e &= ~3u;
	return e;
}

// The window a shape's memory is in: the low windows for the D forms and
// lswi and stswi with rA = 0, whose address is the displacement or 0
static uint32 isa_cwin(const isa_row &r, const isa_shape &s, uint32 win)
{
	if (isa_ext(r) && s.a == 0 && isa_role(r)[1] == FR_GA0) {
		const int mk = isa_role(r)[4];
		if (mk == MK_D || mk == MK_MULT)
			return ISA_LWIN;
		if (mk == MK_STRI)
			return ISA_ZWIN;
	}
	return win;
}

static bool isa_gpr_layout(int layout)
{
	return layout == IL_LOAD || layout == IL_STORE || layout == IL_LVS || layout == IL_DST;
}

static uint32 isa_encode(const isa_row &r, const isa_shape &s, int imm)
{
	uint32 op = r.op;
	if (s.d >= 0) op |= s.d << 21;
	if (s.a >= 0) op |= s.a << 16;
	if (s.b >= 0) op |= s.b << 11;
	if (s.c >= 0) op |= s.c << 6;
	switch (r.imm) {
	case II_U2: case II_U3: case II_U4: case II_U5: case II_S5: op |= imm << 16; break;
	case II_SH4: op |= imm << 6; break;
	case II_STRM: op |= imm << 21; break;
	case II_SIMM: op |= isa_edge16[imm]; break;
	case II_DISP:
		if (isa_cwin(r, s, 0) == ISA_LWIN)
			op |= ISA_LWIN + isa_low_off(r, s, imm);
		else
			op |= isa_disp[imm];
		break;
	case II_SH5: op |= imm << 11; break;
	case II_RLW: op |= (isa_rlw[imm][0] << 11) | (isa_rlw[imm][1] << 6) | (isa_rlw[imm][2] << 1); break;
	case II_RLWNM: op |= (isa_rlwnm[imm][0] << 6) | (isa_rlwnm[imm][1] << 1); break;
	case II_FXM: op |= isa_fxm[imm] << 12; break;
	case II_FM: op |= isa_fxm[imm] << 17; break;
	case II_FSFI: op |= (isa_fsfi[imm][0] << 23) | (isa_fsfi[imm][1] << 12); break;
	case II_FSB: op |= imm << 21; break;
	case II_NB: op |= isa_nb[imm] << 11; break;
	case II_CRFS: op |= imm << 18; break;
	case II_BRL: op |= (imm ? -0x40 : 0x40) & 0x03fffffc; break;
	case II_BRA: op |= ISA_ABS; break;
	case II_BCR: op |= (isa_bo13[imm / 2] << 21) | ((imm & 1 ? -0x40 : 0x40) & 0xfffc); break;
	case II_BCA: op |= (isa_bo13[imm] << 21) | ISA_ABS; break;
	case II_BO13: op |= isa_bo13[imm] << 21; break;
	case II_BO7: op |= isa_bo7[imm] << 21; break;
	}
	return op;
}

// The registers an integer or FP row reads and writes
struct isa_ops {
	int gv[4], ngv;		// GPRs read as values, in operand order
	int ga[4], nga;		// Every GPR read, addresses too (a range: its first)
	int fv[4], nfv;		// FPRs read, in operand order (frA, frC, frB)
	int gd[2], ngd;		// GPRs written (a range: its first)
	int fd;				// The FPR written, or -1
};

static void isa_ext_ops(const isa_row &r, const isa_shape &s, isa_ops &o)
{
	o.ngv = o.nga = o.nfv = o.ngd = 0;
	o.fd = -1;
	const uint8 *role = isa_role(r);
	// The fields in operand order, d, a, c, b, and their roles' places
	const int field[4] = { s.d, s.a, s.c, s.b }, place[4] = { 0, 1, 3, 2 };
	for (int i = 0; i < 4; i++) {
		const int v = field[i];
		switch (role[place[i]]) {
		case FR_GS: o.gv[o.ngv++] = v; o.ga[o.nga++] = v; break;
		case FR_GSD: o.gv[o.ngv++] = v; o.ga[o.nga++] = v; o.gd[o.ngd++] = v; break;
		case FR_GS0: if (v) { o.gv[o.ngv++] = v; o.ga[o.nga++] = v; } break;
		case FR_GA0: if (v) o.ga[o.nga++] = v; break;
		case FR_GAU: o.ga[o.nga++] = v; o.gd[o.ngd++] = v; break;
		case FR_GX: case FR_GRS: o.ga[o.nga++] = v; break;
		case FR_GD: case FR_GR: o.gd[o.ngd++] = v; break;
		case FR_FS: o.fv[o.nfv++] = v; break;
		case FR_FD: o.fd = v; break;
		}
	}
}

// The GPRs an integer or FP row may write, ranges whole (xer: the
// count of lswx)
static void isa_written(const isa_row &r, const isa_shape &s, int imm, uint32 xer, bool w[32])
{
	memset(w, 0, 32 * sizeof(bool));
	const uint8 *role = isa_role(r);
	const int field[4] = { s.d, s.a, s.b, s.c };
	for (int i = 0; i < 4; i++) {
		switch (role[i]) {
		case FR_GD: case FR_GSD: case FR_GAU:
			w[field[i]] = true;
			break;
		case FR_GR: {
			const int n = role[4] == MK_MULT ? 32 - s.d : (int)(isa_mem_size(r, s, imm, xer) + 3) / 4;
			for (int j = 0; j < n; j++)
				w[(s.d + j) & 31] = true;
			break;
		}
		}
	}
}

// May it write memory? (Of the cache instructions, dcbz only.)
static bool isa_writes_mem(const isa_row &r)
{
	const uint8 *role = isa_role(r);
	if (r.layout == IL_CACHE)
		return strcmp(r.name, "dcbz") == 0;
	return role[4] != MK_NONE && (role[0] == FR_GS || role[0] == FR_FS || role[0] == FR_GRS);
}

// The effective address of an integer or FP row's access, from the
// state before it
static uint32 isa_ext_ea(const isa_row &r, const isa_shape &s, uint32 op, const isa_state &in)
{
	const uint32 base = s.a > 0 ? in.gpr[s.a] : 0;
	switch (isa_role(r)[4]) {
	case MK_D: case MK_MULT: return base + (uint32)(int32)(int16)(op & 0xffff);
	case MK_STRI: return base;
	case MK_X: case MK_STRX: return base + in.gpr[s.b];
	default: return 0;
	}
}

// The VRs the instruction reads
static int isa_vr_sources(const isa_row &r, const isa_shape &s, int out[4])
{
	int n = 0;
	if (isa_ext(r))
		return 0;
	switch (r.layout) {
	case IL_LOAD: case IL_LVS: case IL_DST: case IL_DSS: case IL_DSI: case IL_MFVSCR:
		break;
	case IL_STORE:
		out[n++] = s.d;
		break;
	default:
		if (s.a >= 0) out[n++] = s.a;
		if (s.b >= 0) out[n++] = s.b;
		if (s.c >= 0) out[n++] = s.c;
		break;
	}
	return n;
}

// The GPRs it reads (rA = 0 reads none)
static int isa_gpr_sources(const isa_row &r, const isa_shape &s, int out[2])
{
	int n = 0;
	if (isa_gpr_layout(r.layout)) {
		if (s.a > 0 || r.layout == IL_DST) out[n++] = s.a;
		out[n++] = s.b;
	}
	return n;
}

// The VR it writes, or -1
static int isa_vr_dest(const isa_row &r, const isa_shape &s)
{
	if (isa_ext(r))
		return -1;
	switch (r.layout) {
	case IL_STORE: case IL_DST: case IL_DSS: case IL_MTVSCR:
		return -1;
	default:
		return s.d;
	}
}

static std::string isa_row_key(const isa_row &r)
{
	std::string k = r.name;
	if (r.variant) {
		k += "[";
		k += r.variant;
		k += "]";
	}
	return k;
}

// Operand values for each class
static const uint32 isa_edge8[] = { 0x00, 0x01, 0x02, 0x7e, 0x7f, 0x80, 0x81, 0xfe, 0xff };
static const uint32 isa_edge32[] = {
	0x00000000, 0x00000001, 0x00000002, 0x0000007f, 0x00000080, 0x000000ff, 0x00000100,
	0x00007fff, 0x00008000, 0x0000ffff, 0x00010000, 0x7ffffffe, 0x7fffffff, 0x80000000,
	0x80000001, 0xfffffffe, 0xffffffff
};
// Normals that round or convert at a boundary
static const uint32 isa_fp_values[] = {
	0x3f000000, 0x3fc00000, 0x40200000, 0xbf000000, 0xbfc00000, 0x3effffff, 0x3f800001,
	0x4b000000, 0x4affffff, 0x4b7fffff, 0x4effffff, 0x4f000000, 0xcf000000, 0xcf000001,
	0x4f7fffff, 0x4f800000, 0x3f800000, 0xbf800000, 0x40400000, 0x47000000, 0x477fff00,
	0x3dcccccd, 0x3eaaaaab, 0x5f000000, 0x2f000000, 0xc6fffe00, 0x46fffe00,
};
// Zeros, infinities, quiet and signalling NaNs, denormals, extremes
static const uint32 isa_fpx_values[] = {
	0x00000000, 0x80000000, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x7fc12345,
	0xffd55555, 0x7f800001, 0xff800001, 0x7fa00000, 0xffbfffff, 0x00000001, 0x80000001,
	0x007fffff, 0x807fffff, 0x00400000, 0x80400000, 0x00800000, 0x80800000, 0x00800001,
	0x7f7fffff, 0xff7fffff, 0x7f000000, 0x3f800000, 0xbf800000, 0x01000000, 0x72000000,
	0x4f000000, 0x0d000000,
};

static uint32 isa_fp_normal(isa_rng &g)
{
	const uint32 s = g.below(2) << 31;
	const uint32 e = (64 + g.below(127)) << 23;
	return s | e | (g.u32() & 0x7fffff);
}

// The integer rows' edge values: isa_edge32 and shift counts
static const uint32 isa_edge_gpr[] = {
	0x00000000, 0x00000001, 0x00000002, 0x0000001f, 0x00000020, 0x00000021, 0x0000003f, 0x00000040,
	0x0000007f, 0x00000080, 0x000000ff, 0x00000100, 0x00007fff, 0x00008000, 0x0000ffff, 0x00010000,
	0x7ffffffe, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff
};

// Doubles: zeros, infinities, quiet and signalling NaNs, denormals,
// extremes, single precision's limits, the limits of fctiw, halves
static const uint64 isa_fpd_values[] = {
	0x0000000000000000ULL, 0x8000000000000000ULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL,
	0x7ff8000000000000ULL, 0xfff8000000000000ULL, 0x7ff8000000012345ULL, 0x7ff0000000000001ULL,
	0xfff4000000000000ULL, 0x7ff7ffffffffffffULL,
	0x0000000000000001ULL, 0x8000000000000001ULL, 0x000fffffffffffffULL, 0x0010000000000000ULL,
	0x7fefffffffffffffULL, 0xffefffffffffffffULL, 0x3ff0000000000000ULL, 0xbff0000000000000ULL,
	0x47efffffe0000000ULL, 0x47efffffffffffffULL, 0x47f0000000000000ULL,		// FLT_MAX, above it, 2^128
	0x3810000000000000ULL, 0x380fffffffffffffULL, 0x36a0000000000000ULL,		// FLT_MIN, below it, 2^-149
	0x3690000000000000ULL, 0x36a8000000000000ULL,								// 2^-150, 1.5 * 2^-149
	0x41e0000000000000ULL, 0xc1e0000000000000ULL, 0x41dfffffffc00000ULL,		// 2^31, -2^31, 2^31 - 1
	0xc1e0000000200000ULL, 0x41efffffffe00000ULL,								// -2^31 - 1, 2^32 - 1
	0x3fe0000000000000ULL, 0x3ff8000000000000ULL, 0x4004000000000000ULL,		// 0.5, 1.5, 2.5
	0x3ff0000000000001ULL, 0x3fefffffffffffffULL,								// 1 + ulp, 1 - ulp
};

// A single as the double of the same value, bit for bit (NaN payloads
// kept, denormals normalised)
static uint64 isa_s2d(uint32 x)
{
	const uint64 s = (uint64)(x >> 31) << 63;
	const uint32 e = (x >> 23) & 0xff, m = x & 0x7fffff;
	if (e == 0xff)
		return s | 0x7ff0000000000000ULL | ((uint64)m << 29);
	if (e == 0) {
		if (m == 0)
			return s;
		uint32 mm = m;
		int sh = 0;
		while (!(mm & 0x800000)) {
			mm <<= 1;
			sh++;
		}
		return s | ((uint64)(897 - sh) << 52) | ((uint64)(mm & 0x7fffff) << 29);
	}
	return s | ((uint64)(e - 127 + 1023) << 52) | ((uint64)m << 29);
}

// An FPR's value for the fp and fpx classes
static uint64 isa_gen_fpr(isa_rng &g, int cls)
{
	const uint64 frac = 0x000fffffffffffffULL;
	if (cls == IC_FPX) {
		switch (g.below(8)) {
		case 0: return g.next();
		case 1: {		// A denormal
			const uint64 s = (uint64)g.below(2) << 63;
			return s | (g.next() & frac);
		}
		case 2: {		// In the range of single precision's denormals
			const uint64 s = (uint64)g.below(2) << 63;
			const uint64 e = (uint64)(1023 - 127 - g.below(24)) << 52;
			return s | e | (g.next() & frac);
		}
		case 3: return isa_s2d(isa_fpx_values[g.below(ISA_N(isa_fpx_values))]);
		default: return isa_fpd_values[g.below(ISA_N(isa_fpd_values))];
		}
	}
	switch (g.below(4)) {
	case 0: case 1: {
		const uint64 s = (uint64)g.below(2) << 63;
		const uint64 e = (uint64)(1023 - 64 + g.below(129)) << 52;
		return s | e | (g.next() & frac);
	}
	case 2: return isa_s2d(isa_fp_values[g.below(ISA_N(isa_fp_values))]);
	default: {
		// A single, with bits below single precision now and then
		uint64 d = isa_s2d(isa_fp_normal(g));
		if (g.below(2))
			d |= g.next() & 0x1fffffff;
		return d;
	}
	}
}

// The first cases of the fpx class: operands in order (frA, frC, frB)
static const uint64 isa_fp_pinned[][3] = {
	{ 0x7ff0000000000000ULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL },	// inf, inf, -inf
	{ 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x3ff0000000000000ULL },	// inf, -inf, 1
	{ 0x0000000000000000ULL, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL },	// 0, inf, 1
	{ 0x0000000000000000ULL, 0x0000000000000000ULL, 0x8000000000000000ULL },	// 0, 0, -0
	{ 0x7ff4000000000000ULL, 0x7ff8000000000000ULL, 0x3ff0000000000000ULL },	// SNaN, QNaN, 1
	{ 0x7ff8000000000abcULL, 0xfff4000000000defULL, 0x3ff0000000000000ULL },	// QNaN, SNaN, 1
	{ 0x3ff8000000000000ULL, 0x0000000000000000ULL, 0x3ff8000000000000ULL },	// 1.5, 0, 1.5
	{ 0xbff0000000000000ULL, 0x4000000000000000ULL, 0x0000000000000000ULL },	// -1, 2, 0
};
// And of the integer edge class
static const uint32 isa_gpr_pinned[][3] = {
	{ 0x80000000, 0xffffffff, 0 }, { 0x7fffffff, 0, 0 }, { 0, 0, 0 },
};

// The saturating and pack rows: the first cases' two sources, pinned to
// vectors that clip at either end, clip in some lanes only, or clip in none
// (so VSCR[SAT] stays clear). Each word is read as its bytes, halves and
// the whole word, so one pair covers the three widths.
static const uint32 isa_sat_pinned[][2][4] = {
	// 0: no lane clips, add or subtract, signed or unsigned
	{ { 0x10203040, 0x50607040, 0x0a141e28, 0x32465a6e }, { 0x01020304, 0x05060708, 0x00010002, 0x00030004 } },
	{ { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff }, { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff } },	// unsigned add: max
	{ { 0x00000000, 0x00000000, 0x00000000, 0x00000000 }, { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff } },	// unsigned subtract: min
	{ { 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f }, { 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f } },	// signed add: max
	{ { 0x80808080, 0x80808080, 0x80808080, 0x80808080 }, { 0x80808080, 0x80808080, 0x80808080, 0x80808080 } },	// signed add: min
	{ { 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f }, { 0x80808080, 0x80808080, 0x80808080, 0x80808080 } },	// signed subtract: max
	{ { 0x80808080, 0x80808080, 0x80808080, 0x80808080 }, { 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f, 0x7f7f7f7f } },	// signed subtract: min
	// 7 to 9: lanes that clip and lanes that do not, in one register
	{ { 0x7f018000, 0x7f018000, 0x7f018000, 0x7f018000 }, { 0x017f807f, 0x017f807f, 0x017f807f, 0x017f807f } },
	{ { 0x7fff8000, 0x00017ffe, 0x8000fffe, 0x7fff0001 }, { 0x7fff7fff, 0x80000001, 0x7fff8000, 0x00017fff } },
	{ { 0x7fffffff, 0x80000000, 0x00000001, 0xffffffff }, { 0x00000001, 0xffffffff, 0x7fffffff, 0x80000000 } },
	// 10: halves that clip at both ends (signed) and the values that do not
	{ { 0x007f0080, 0xff80ff7f, 0x00000100, 0xfe00ffff }, { 0x00010080, 0xff7f007f, 0x7fff8000, 0x00080800 } },
	// 11: words that clip at both ends (signed), and the values that do not
	{ { 0x00007fff, 0x00008000, 0xffff8000, 0xffff7fff }, { 0x00010000, 0xffff0000, 0x7fffffff, 0x80000000 } },
	// 12, 13: unsigned halves and words that clip at the top and the bottom
	{ { 0x00ff0100, 0xffff0080, 0x00010000, 0x00000001 }, { 0xff000001, 0x0100ff00, 0x80008000, 0x7fff0100 } },
	{ { 0x0000ffff, 0x00010000, 0xffffffff, 0x00000000 }, { 0x0000ffff, 0x0000ffff, 0x80000000, 0x7fffffff } },
	// 14, 15: no lane clips when packed: halves and words in range at both ends
	{ { 0x007f0001, 0x00100020, 0x00300040, 0x007e0005 }, { 0x00010002, 0x00030004, 0x00500060, 0x00700001 } },
	{ { 0x00000001, 0x00007fff, 0x00001000, 0x00000100 }, { 0x00000002, 0x00002000, 0x00007000, 0x00000f00 } },
};

// The rows whose inputs isa_sat_pinned sets
static bool isa_sat_row(const isa_row &r)
{
	static const char *const names[] = {
		"vaddubs", "vaddsbs", "vadduhs", "vaddshs", "vadduws", "vaddsws",
		"vsububs", "vsubsbs", "vsubuhs", "vsubshs", "vsubuws", "vsubsws",
		"vpkshss", "vpkshus", "vpkswss", "vpkswus", "vpkuhus", "vpkuwus",
	};
	for (size_t i = 0; i < ISA_N(names); i++)
		if (!strcmp(r.name, names[i]))
			return true;
	return false;
}

// The msum class: the first cases fill each source with one word in every
// lane, the edges of the multiply-sums (zero, all ones, the signed and
// unsigned halfword and byte limits, sums that overflow 32 bits, the
// rounding constant of vmhraddshs); the rest are the edge class's
static const uint32 isa_msum_pinned[][3] = {
	{ 0x00000000, 0x00000000, 0x00000000 },		// Zero vectors
	{ 0xffffffff, 0xffffffff, 0xffffffff },		// Bytes 0xff, halves 0xffff, words -1
	{ 0x80808080, 0x80808080, 0x80000000 },		// Bytes 0x80, the least word
	{ 0x80008000, 0x80008000, 0x80000000 },		// Halves -0x8000: products 2^30 each
	{ 0x7fff7fff, 0x7fff7fff, 0x7fffffff },		// Halves 0x7fff, the greatest word
	{ 0xffffffff, 0x80008000, 0x7fffffff },		// Unsigned maxima against signed minima
	{ 0x00010001, 0x00010001, 0xfffffffe },		// Ones, and -2 in the accumulator
	{ 0x80008000, 0x7fff7fff, 0x80000000 },		// Mixed signs, the least word
	{ 0x00020002, 0x40004000, 0x0000ffff },		// vmhraddshs: products at the rounding constant
	{ 0x80008000, 0x80008000, 0x00000000 },		// Products 2^30 with a zero accumulator
};

static void isa_gen_vr(isa_rng &g, int cls, uint32 v[4])
{
	switch (cls) {
	case IC_EDGE: {
		// Lanes of one width, each an edge value of that width now and then
		// a random one
		const int w = 1 << g.below(3);
		for (int k = 0; k < 4; k++)
			v[k] = 0;
		for (int off = 0; off < 16; off += w) {
			uint32 x;
			if (g.below(8) == 0)
				x = g.u32();
			else if (w == 1)
				x = isa_edge8[g.below(ISA_N(isa_edge8))];
			else if (w == 2)
				x = isa_edge16[g.below(ISA_N(isa_edge16))];
			else
				x = isa_edge32[g.below(ISA_N(isa_edge32))];
			if (w < 4)
				x &= (1u << (w * 8)) - 1;
			v[off / 4] |= x << ((4 - w - off % 4) * 8);
		}
		break;
	}
	case IC_FP:
		for (int k = 0; k < 4; k++)
			v[k] = g.below(4) ? isa_fp_normal(g) : isa_fp_values[g.below(ISA_N(isa_fp_values))];
		break;
	case IC_FPX:
		for (int k = 0; k < 4; k++) {
			const uint32 c = g.below(8);
			if (c == 0)
				v[k] = g.u32();
			else if (c == 1) {		// A denormal
				const uint32 s = g.below(2) << 31;
				v[k] = s | (g.u32() & 0x7fffff);
			} else if (c == 2)
				v[k] = isa_fp_normal(g);
			else
				v[k] = isa_fpx_values[g.below(ISA_N(isa_fpx_values))];
		}
		break;
	default:
		for (int k = 0; k < 4; k++)
			v[k] = g.u32();
		break;
	}
}

// A state element as text, for the reports: 0-31 GPRs, 32-63 FPRs, 64-95
// VRs, then CR, XER, LR, CTR, FPSCR, VSCR, the extra state, then the
// window in 16 bytes
enum {
	ISA_EL_GPR = 0, ISA_EL_FPR = 32, ISA_EL_VR = 64, ISA_EL_CR = 96, ISA_EL_XER, ISA_EL_LR,
	ISA_EL_CTR, ISA_EL_FPSCR, ISA_EL_VSCR, ISA_EL_VRSAVE, ISA_EL_RSV, ISA_EL_EXIT, ISA_EL_HOSTRN,
	ISA_EL_MEM, ISA_EL_COUNT = ISA_EL_MEM + ISA_WIN_SIZE / 16
};

enum { ISA_NAME_SIZE = 16, ISA_VALUE_SIZE = 48 };

static void isa_element(const isa_state &s, const uint32 *bias, int e, char *name, char *value)
{
	static const char *const sprs[] = { "cr", "xer", "lr", "ctr", "fpscr", "vscr", "vrsave", "rsv", "exit", "hostrn" };
	if (e < ISA_EL_FPR) {
		snprintf(name, ISA_NAME_SIZE, "r%d", e);
		snprintf(value, ISA_VALUE_SIZE, bias[e] ? "%08x(win)" : "%08x", s.gpr[e] - bias[e]);
	} else if (e < ISA_EL_VR) {
		const int i = e - ISA_EL_FPR;
		snprintf(name, ISA_NAME_SIZE, "f%d", i);
		snprintf(value, ISA_VALUE_SIZE, "%08x%08x", (uint32)(s.fpr[i] >> 32), (uint32)s.fpr[i]);
	} else if (e < ISA_EL_CR) {
		const int i = e - ISA_EL_VR;
		snprintf(name, ISA_NAME_SIZE, "v%d", i);
		snprintf(value, ISA_VALUE_SIZE, "%08x %08x %08x %08x", s.vr[i][0], s.vr[i][1], s.vr[i][2], s.vr[i][3]);
	} else if (e == ISA_EL_RSV) {
		snprintf(name, ISA_NAME_SIZE, "rsv");
		if (s.rsv_valid)
			snprintf(value, ISA_VALUE_SIZE, "%08x(win)", s.rsv_addr);
		else
			snprintf(value, ISA_VALUE_SIZE, "none");
	} else if (e < ISA_EL_MEM) {
		const uint32 v[] = { s.cr, s.xer, s.lr, s.ctr, s.fpscr, s.vscr, s.vrsave, 0, s.exit, s.hostrn };
		snprintf(name, ISA_NAME_SIZE, "%s", sprs[e - ISA_EL_CR]);
		snprintf(value, ISA_VALUE_SIZE, "%08x", v[e - ISA_EL_CR]);
	} else {
		const int off = (e - ISA_EL_MEM) * 16;
		const uint8 *m = s.mem + off;
		snprintf(name, ISA_NAME_SIZE, "mem+%03x", off);
		value[0] = 0;
		for (int i = 0; i < 16; i += 4)
			snprintf(value + strlen(value), ISA_VALUE_SIZE - strlen(value), "%s%02x%02x%02x%02x", i ? " " : "", m[i], m[i + 1], m[i + 2], m[i + 3]);
	}
}

// Each element that differs between a and b (b_bias: b's, if not a's)
static void isa_print_diff(const char *an, const isa_state &a, const char *bn, const isa_state &b, const uint32 *bias,
						   const uint32 *b_bias = NULL)
{
	char name[ISA_NAME_SIZE], va[ISA_VALUE_SIZE], vb[ISA_VALUE_SIZE];
	for (int e = 0; e < ISA_EL_COUNT; e++) {
		isa_element(a, bias, e, name, va);
		isa_element(b, b_bias ? b_bias : bias, e, name, vb);
		if (strcmp(va, vb))
			fprintf(stderr, "ISA-TEST:       %-8s %s: %s, %s: %s\n", name, an, va, bn, vb);
	}
}

// The host's rounding mode, numbered as FPSCR[RN] numbers it. A 32-bit x86
// build without HAVE_FENV_H (Windows) links mathlib's own fesetround, which
// takes the x87 control word's bits, not those of the compiler's <fenv.h>.
#if defined(__i386__) && !defined(HAVE_FENV_H)
static const int isa_fe_modes[4] = { 0x000, 0xc00, 0x800, 0x400 };
#else
static const int isa_fe_modes[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
#endif
static uint32 isa_host_rn()
{
	const int m = fegetround();
	for (int i = 0; i < 4; i++)
		if (m == isa_fe_modes[i])
			return i;
	return 4;
}

// Where a routine ended, as isa_state::exit numbers it
enum { ISA_EXIT_END, ISA_EXIT_FWD, ISA_EXIT_BACK, ISA_EXIT_ABS, ISA_EXIT_ILLEGAL, ISA_EXIT_ELSE = 0xff };

// The illegal instructions run, a taken trap among them: counted in place
// of their messages while the test runs
static uint32 isa_illegal_count;
static void isa_illegal_seen(powerpc_cpu *, uint32)
{
	isa_illegal_count++;
}

// Whether a trap's TO field traps for a and b, as the architecture says
static bool isa_trap_taken(uint32 to, uint32 a, uint32 b)
{
	return ((to & 0x10) && (int32)a < (int32)b) || ((to & 0x08) && (int32)a > (int32)b)
		|| ((to & 0x04) && a == b) || ((to & 0x02) && a < b) || ((to & 0x01) && a > b);
}

/*
 *  The test
 */

static const char *const isa_leg_names[] = { "interp", "interp-block", "jit", "jit-block" };
enum { LEG_INTERP, LEG_INTERP_BLOCK, LEG_JIT, LEG_JIT_BLOCK, LEG_COUNT };

struct isa_line { int ncases; uint64 digest; };
typedef std::map<std::string, isa_line> isa_lines;		// "row class" -> result

// The first case that differs from the interpreter, for one row, class and leg
struct isa_detail {
	std::string key, where;
	int leg;
	uint32 op;
	int row, shape;
	isa_state in, ref, got;
	uint32 bias_in[32], bias_out[32];
};

struct isa_exception {
	std::string row, cls, engine, reason;
	bool used;
};

struct isa_tester {
	sheepshaver_cpu *cpu;
	uint32 win, code;
	bool jit_avail;
	// The row and routine running: the window its memory is in; whether
	// LR and CTR hold addresses relative to the op (the branches'
	// targets); the op's address and the routine's last EXEC_RETURN; an
	// integer or FP row; mftb's rD, or -1
	uint32 cur_win;
	bool cur_lr_rel, cur_ctr_rel;
	uint32 cur_op, cur_end, lr_off, ctr_off;
	bool cur_ext;
	int cur_mftb;
	// isa_illegal_count when the case started
	uint32 illegal_mark;
	// Whether the last case on an interpreter's leg had FPSCR[OE] or
	// FPSCR[UE] set (fast_case); the fast handlers' runs at the last
	// fast_note
	bool fast_full;
	uint64 fast_mark;

	isa_tester(sheepshaver_cpu *c) : cpu(c), cur_win(0), cur_lr_rel(false), cur_ctr_rel(false),
		cur_op(0), cur_end(0), lr_off(0), ctr_off(0), cur_ext(false), cur_mftb(-1), illegal_mark(0),
		fast_full(false), fast_mark(0) { }

	// For each row, before its cases
	void begin_row(const isa_row &r)
	{
		cur_ext = isa_ext(r);
		cur_lr_rel = isa_branch(r);
		cur_ctr_rel = r.layout == IL_BCCTR;
		cur_win = win;
	}

	void set(const isa_state &s)
	{
		for (int i = 0; i < 32; i++) {
			cpu->gpr(i) = s.gpr[i];
			cpu->fpr_dw(i) = s.fpr[i];
			for (int k = 0; k < 4; k++)
				cpu->vr(i).w[k] = s.vr[i][k];
		}
		cpu->cr().set(s.cr);
		cpu->xer().set(s.xer);
		cpu->lr() = s.lr + lr_off;
		cpu->ctr() = s.ctr + ctr_off;
		cpu->fpscr() = s.fpscr;
		cpu->vscr().set(s.vscr);
		cpu->vrsave() = s.vrsave;
		cpu->reservation_valid() = s.rsv_valid;
		cpu->reservation_addr() = cur_win + s.rsv_addr;
		fesetround(isa_fe_modes[s.fpscr & 3]);
		feclearexcept(FE_ALL_EXCEPT);
		memcpy(Mac2HostAddr(cur_win), s.mem, ISA_WIN_SIZE);
		illegal_mark = isa_illegal_count;
	}

	void get(isa_state &s)
	{
		for (int i = 0; i < 32; i++) {
			s.gpr[i] = cpu->gpr(i);
			s.fpr[i] = cpu->fpr_dw(i);
			for (int k = 0; k < 4; k++)
				s.vr[i][k] = cpu->vr(i).w[k];
		}
		s.cr = cpu->cr().get();
		s.xer = cpu->xer().get();
		s.lr = cpu->lr() - lr_off;
		s.ctr = cpu->ctr() - ctr_off;
		s.fpscr = cpu->fpscr();
		s.vscr = cpu->vscr().get();
		s.vrsave = s.rsv_valid = s.rsv_addr = s.exit = s.hostrn = 0;
		if (cur_ext) {
			s.vrsave = cpu->vrsave();
			s.rsv_valid = cpu->reservation_valid();
			s.rsv_addr = s.rsv_valid ? cpu->reservation_addr() - cur_win : 0;
			const uint32 pc = cpu->pc();
			s.exit = pc == cur_end ? ISA_EXIT_END : pc == cur_op + 0x48 ? ISA_EXIT_FWD
				: pc == cur_op - 0x38 ? ISA_EXIT_BACK : pc == ISA_ABS + 8 ? ISA_EXIT_ABS : ISA_EXIT_ELSE;
			if (isa_illegal_count != illegal_mark)
				s.exit = s.exit == ISA_EXIT_END && isa_illegal_count == illegal_mark + 1 ? ISA_EXIT_ILLEGAL : ISA_EXIT_ELSE;
			s.hostrn = isa_host_rn();
			if (cur_mftb >= 0)
				s.gpr[cur_mftb] = 0;
		}
		memcpy(s.mem, Mac2HostAddr(cur_win), ISA_WIN_SIZE);
	}

	// Run the routine from routine; op is the instruction's address in it,
	// end its last EXEC_RETURN's
	void run(int leg, uint32 routine, uint32 op, uint32 end, const isa_state &in, isa_state &out)
	{
		select_jit(jit_avail && leg >= LEG_JIT);
		cur_op = op;
		cur_end = end;
		lr_off = cur_lr_rel ? op : 0;
		ctr_off = cur_ctr_rel ? op : 0;
		set(in);
		fast_case(leg < LEG_JIT);
		cpu->execute(routine);
		get(out);
	}

	// The handlers for OE and UE clear (fp_enables_set, ppc-cpu.cpp). A
	// quarter of the rows' cases set one of them, which drops the decoded
	// blocks, and the blocks decoded then keep the full handlers. On an
	// interpreter's leg, a case with both clear after one with either set
	// drops them too, so that it runs the fast ones. No case counts
	// towards the limit of drops that stops the fast handlers in a program
	// (flush does the same for the other tests).
	void fast_case(bool interp)
	{
		cpu->fp_fast_test_restart();
		if (!interp)
			return;
		const bool enabled = (cpu->fpscr() & (PPC_FPSCR_OE | PPC_FPSCR_UE)) != 0;
		if (fast_full && !enabled)
			cpu->invalidate_decode_cache();
		fast_full = enabled;
	}

	// In a build with PPC_FP_ENABLES_ASSERT, which checks at each run of a
	// fast handler that OE and UE are clear: how often they ran in a test
	void fast_note(const char *what)
	{
#if PPC_FP_ENABLES_ASSERT
		const uint64 n = cpu->fp_fast_runs();
		if (what)
			fprintf(stderr, "ISA-TEST: PPC_FP_ENABLES_ASSERT: the fast FP handlers ran %llu times in %s\n",
					(unsigned long long)(n - fast_mark), what);
		fast_mark = n;
#else
		(void)what;
#endif
	}

	// Did the JIT compile the routine up to and including op_index?
	bool compiled(uint32 routine, int op_index)
	{
#if PPC_A64_JIT
		ppc_jit_block blk;
		return ppc_jit_aarch64_compile(routine, (const uint8 *)Mac2HostAddr(RAMBase), RAMBase, RAMSize, &blk)
			&& blk.n_insns > op_index;
#elif PPC_ENABLE_JIT
		// Did the routine just run as one dyngen block, up to op_index?
		return cpu->dyngen_block_reaches(routine, routine + 4 * op_index);
#else
		return false;
#endif
	}

	// The next routines run on the JIT, or on the interpreter
	void select_jit(bool on)
	{
#if PPC_A64_JIT
		ppc_jit_a64_enabled = on;
#endif
#if PPC_ENABLE_JIT
		// The decode cache and the dyngen JIT file their blocks in the
		// same table: empty it on each change from one to the other
		if (cpu->use_jit != on) {
			cpu->use_jit = on;
			cpu->invalidate_cache();
		}
#endif
	}

	void flush()
	{
#if PPC_A64_JIT
		ppc_jit_a64_enabled = jit_avail;
#endif
		cpu->invalidate_cache();
		cpu->fp_fast_test_restart();
	}

	// The integer and FP rows' part of preset(): after the draws every row
	// makes, so that the AltiVec rows' cases stay as they were
	void preset_ext(const isa_row &r, const isa_shape &s, int cls, int k, int imm, isa_rng &g, isa_state &st, uint32 *bias)
	{
		isa_ops o;
		isa_ext_ops(r, s, o);

		// VRSAVE, and a reservation now and then
		st.vrsave = g.u32();
		st.rsv_valid = g.below(2);
		st.rsv_addr = st.rsv_valid ? g.below(ISA_WIN_SIZE) : 0;

		// FPSCR: a rounding mode, and VX as its causes say. A quarter of the
		// cases enable exceptions, with FEX as the enables and causes say.
		st.fpscr |= g.below(4);
		if (st.fpscr & 0x01f80700)
			st.fpscr |= 0x20000000;
		if (g.below(4) == 0) {
			st.fpscr |= g.u32() & 0xfc;
			const uint32 f = st.fpscr;
			if (((f >> 29) & (f >> 7) & 1) | ((f >> 28) & (f >> 6) & 1) | ((f >> 27) & (f >> 5) & 1)
				| ((f >> 26) & (f >> 4) & 1) | ((f >> 25) & (f >> 3) & 1))
				st.fpscr |= 0x40000000;
		}
		st.hostrn = st.fpscr & 3;		// As set() leaves the host, for the reports

		// r29, whose CR0 the long routine sets first, is 0 now and then
		if (g.below(3) == 0)
			st.gpr[29] = 0;

		// The branches: LR (and bcctr's CTR) 0x40 before or after the op,
		// with the low bits set now and then; bc's and bclr's CTR at the
		// edges of its count half the time
		if (isa_branch(r)) {
			const uint32 lr_base = g.below(2) ? 0x40 : (uint32)-0x40;
			st.lr = lr_base + g.below(4);
			if (r.layout == IL_BCCTR) {
				const uint32 ctr_base = g.below(2) ? 0x40 : (uint32)-0x40;
				st.ctr = ctr_base + g.below(4);
			} else if (g.below(2)) {
				static const uint32 ctrs[] = { 0, 1, 2, 0xffffffff, 0x80000000 };
				st.ctr = ctrs[g.below(ISA_N(ctrs))];
			}
		}

		// Operands: the edge class's GPRs, the first cases pinned
		if (cls == IC_EDGE)
			for (int i = 0; i < o.ngv; i++) {
				if (k < ISA_N(isa_gpr_pinned))
					st.gpr[o.gv[i]] = isa_gpr_pinned[k][i < 3 ? i : 2];
				else if (g.below(8))
					st.gpr[o.gv[i]] = isa_edge_gpr[g.below(ISA_N(isa_edge_gpr))];
				else
					st.gpr[o.gv[i]] = g.u32();
			}
		// The FP classes' FPRs, the fpx class's first cases pinned
		if (cls == IC_FP || cls == IC_FPX)
			for (int i = 0; i < o.nfv; i++) {
				if (cls == IC_FPX && k < ISA_N(isa_fp_pinned))
					st.fpr[o.fv[i]] = isa_fp_pinned[k][i < 3 ? i : 2];
				else
					st.fpr[o.fv[i]] = isa_gen_fpr(g, cls);
			}
		// An FP store's value: half the time one of the FP classes'
		if (isa_fp_store(r) && g.below(2)) {
			const int c = g.below(2) ? IC_FP : IC_FPX;
			st.fpr[s.d] = isa_gen_fpr(g, c);
		}

		// Memory: the address, in the window
		const int mk = isa_role(r)[4];
		if (mk == MK_NONE)
			return;
		if (mk == MK_STRX) {
			// lswx and stswx: a count that stops short of rA and rB
			int regs = 0;
			while (regs < 32) {
				const int reg = (s.d + regs) & 31;
				if ((s.a != 0 && reg == s.a) || reg == s.b)
					break;
				regs++;
			}
			uint32 count = g.below(4 * regs + 1);
			if (count > 0x7f)
				count = 0x7f;
			st.xer = (st.xer & ~0x7fu) | count;
		}
		const uint32 size = isa_mem_size(r, s, imm, st.xer);
		uint32 e;
		if (cur_win != win)		// rA = 0: the D forms' address is the displacement, lswi's and stswi's 0
			e = mk == MK_STRI ? 0 : isa_low_off(r, s, imm);
		else {
			if (cls == IC_PAGE)		// Across the 16 KB boundary at ISA_WIN_SIZE / 2, or next to it
				e = ISA_WIN_SIZE / 2 - size - 4 + g.below(size + 8);
			else {
				e = 0x40 + g.below(ISA_WIN_SIZE - 0x80 - size);
				const uint32 nat = size == 1 || size == 2 || size == 4 || size == 8 || size == 32 ? size : 4;
				if (g.below(2))
					e &= ~(nat - 1);
			}
			if (isa_align4(r))
				e &= ~3u;
		}
		switch (mk) {
		case MK_D: case MK_MULT: case MK_STRI:
			if (s.a != 0) {
				const uint32 disp = mk == MK_STRI ? 0 : (uint32)(int32)(int16)isa_disp[imm];
				st.gpr[s.a] = cur_win + e - disp;
				bias[s.a] = cur_win;
			}
			break;
		case MK_X: case MK_STRX:
			if (s.a == 0) {
				st.gpr[s.b] = cur_win + e;
				bias[s.b] = cur_win;
			} else {
				// Split between rA and rB, either one the base
				const uint32 d = g.u32();
				const int base = g.below(2) ? s.a : s.b, other = base == s.a ? s.b : s.a;
				st.gpr[other] = d;
				st.gpr[base] = cur_win + e - d;
				bias[base] = cur_win;
			}
			break;
		}

		// stwcx.: a reservation, mostly of the address
		if (r.layout == IL_STWCX) {
			st.rsv_valid = g.below(4) != 0;
			st.rsv_addr = 0;
			if (st.rsv_valid) {
				static const int32 near_ea[] = { 0, 0, 0, 4, -4, 8, 1 };
				st.rsv_addr = e + near_ea[g.below(ISA_N(near_ea))];
			}
		}

		// FP loads: a special value at the address, half the time
		if (isa_fp_load(r) && g.below(2)) {
			if (r.size == 4) {
				const uint32 x = isa_fpx_values[g.below(ISA_N(isa_fpx_values))];
				for (int i = 0; i < 4; i++)
					st.mem[e + i] = (uint8)(x >> (24 - 8 * i));
			} else {
				const uint64 x = isa_fpd_values[g.below(ISA_N(isa_fpd_values))];
				for (int i = 0; i < 8; i++)
					st.mem[e + i] = (uint8)(x >> (56 - 8 * i));
			}
		}
	}

	// The state before a case
	void preset(const isa_row &r, const isa_shape &s, int cls, int k, int imm, isa_rng &g, isa_state &st, uint32 *bias)
	{
		for (int i = 0; i < 32; i++) {
			st.gpr[i] = g.u32();
			st.fpr[i] = g.next();
			for (int j = 0; j < 4; j++)
				st.vr[i][j] = g.u32();
			bias[i] = 0;
		}
		st.cr = g.u32();
		st.xer = g.u32() & 0xe000007f;
		st.lr = g.u32();
		st.ctr = g.u32();
		st.fpscr = g.u32() & 0x9ffff700;		// Not FEX, VX, the enables, NI or RN
		st.vscr = g.u32() & 0x00010001;			// NJ and SAT
		for (int i = 0; i < ISA_WIN_SIZE; i += 4) {
			const uint32 x = g.u32();
			st.mem[i] = x >> 24; st.mem[i + 1] = x >> 16; st.mem[i + 2] = x >> 8; st.mem[i + 3] = x;
		}
		st.vrsave = st.rsv_valid = st.rsv_addr = st.exit = st.hostrn = 0;

		int vs[4];
		const int nvs = isa_vr_sources(r, s, vs);
		for (int i = 0; i < nvs; i++) {
			if (cls == IC_MSUM && k < ISA_N(isa_msum_pinned)) {
				for (int w = 0; w < 4; w++)
					st.vr[vs[i]][w] = isa_msum_pinned[k][i < 3 ? i : 2];
			} else
				isa_gen_vr(g, cls == IC_MSUM ? IC_EDGE : cls, st.vr[vs[i]]);
		}
		// The saturating and pack rows' first cases: their sources pinned
		if (cls == IC_EDGE && nvs >= 2 && k < ISA_N(isa_sat_pinned) && isa_sat_row(r))
			for (int w = 0; w < 4; w++) {
				st.vr[vs[0]][w] = isa_sat_pinned[k][0][w];
				st.vr[vs[1]][w] = isa_sat_pinned[k][1][w];
			}

		switch (r.layout) {
		case IL_LOAD:
		case IL_STORE: {
			// An address in the window, split between rA and rB
			const uint32 e = cls == IC_PAGE ? ISA_WIN_SIZE / 2 - 0x20 + g.below(0x40) : 0x40 + g.below(ISA_WIN_SIZE - 0x80);
			const uint32 ea = win + e;
			if (s.a == 0) {
				st.gpr[s.b] = ea;
				bias[s.b] = win;
			} else {
				const uint32 d = g.u32();
				const int base = g.below(2) ? s.a : s.b, other = base == s.a ? s.b : s.a;
				st.gpr[other] = d;
				st.gpr[base] = ea - d;
				bias[base] = win;
			}
			break;
		}
		case IL_LVS: {
			// Every offset in a quadword, twice
			const uint32 base = s.a ? st.gpr[s.a] : 0;
			st.gpr[s.b] = (st.gpr[s.b] & ~15u) | ((k - base) & 15);
			break;
		}
		}
		if (isa_ext(r))
			preset_ext(r, s, cls, k, imm, g, st, bias);

		// The long routine starts with or. r29,r29,r29: CR0 as it leaves it
		const int32 v = (int32)st.gpr[29];
		uint32 f = v < 0 ? 8 : v > 0 ? 4 : 2;
		if (st.xer & 0x80000000)
			f |= 1;
		st.cr = (st.cr & 0x0fffffff) | (f << 28);
	}

	void print_inputs(const char *pfx, const isa_row &r, const isa_shape &s, uint32 op, const isa_state &in, const uint32 *bias)
	{
		char name[ISA_NAME_SIZE], value[ISA_VALUE_SIZE];
		if (isa_ext(r)) {
			isa_ops o;
			isa_ext_ops(r, s, o);
			bool shown[32] = { false };
			for (int i = 0; i < o.nga + o.ngd; i++) {
				const int reg = i < o.nga ? o.ga[i] : o.gd[i - o.nga];
				if (shown[reg])
					continue;
				shown[reg] = true;
				isa_element(in, bias, ISA_EL_GPR + reg, name, value);
				fprintf(stderr, "%s in %-5s %s%s\n", pfx, name, value, i < o.nga ? "" : " (the old value)");
			}
			bool fshown[32] = { false };
			for (int i = 0; i < o.nfv + (o.fd >= 0); i++) {
				const int reg = i < o.nfv ? o.fv[i] : o.fd;
				if (fshown[reg])
					continue;
				fshown[reg] = true;
				isa_element(in, bias, ISA_EL_FPR + reg, name, value);
				fprintf(stderr, "%s in %-5s %s%s\n", pfx, name, value, i < o.nfv ? "" : " (the old value)");
			}
			const int mk = isa_role(r)[4];
			if (mk != MK_NONE) {
				const uint32 cw = isa_cwin(r, s, win), off = isa_ext_ea(r, s, op, in) - cw;
				const uint32 nb = (op >> 11) & 31;
				const uint32 size = mk == MK_STRI ? (nb ? nb : 32) : isa_mem_size(r, s, 0, in.xer);
				if (off < ISA_WIN_SIZE) {
					const uint32 last = off + (size ? size - 1 : 0);
					for (uint32 l = off / 16; l <= last / 16 && l < ISA_WIN_SIZE / 16; l++) {
						isa_element(in, bias, ISA_EL_MEM + l, name, value);
						if (l == off / 16)
							fprintf(stderr, "%s in %-7s %s (ea +%03x, %u bytes)\n", pfx, name, value, off, size);
						else
							fprintf(stderr, "%s in %-7s %s\n", pfx, name, value);
					}
				} else
					fprintf(stderr, "%s ea %08x: outside the window\n", pfx, off + cw);
			}
			fprintf(stderr, "%s in cr %08x xer %08x fpscr %08x lr %08x ctr %08x%s\n", pfx, in.cr, in.xer, in.fpscr,
					in.lr, in.ctr, isa_branch(r) ? " (lr and bcctr's ctr from the op)" : "");
			isa_element(in, bias, ISA_EL_RSV, name, value);
			fprintf(stderr, "%s in vrsave %08x rsv %s\n", pfx, in.vrsave, value);
			return;
		}
		int regs[4], n;
		n = isa_vr_sources(r, s, regs);
		const int d = isa_vr_dest(r, s);
		bool d_read = false;
		for (int i = 0; i < n; i++) {
			bool dup = false;
			for (int j = 0; j < i; j++)
				dup |= regs[j] == regs[i];
			d_read |= regs[i] == d;
			if (dup)
				continue;
			isa_element(in, bias, ISA_EL_VR + regs[i], name, value);
			fprintf(stderr, "%s in %-5s %s\n", pfx, name, value);
		}
		if (d >= 0 && !d_read) {
			isa_element(in, bias, ISA_EL_VR + d, name, value);
			fprintf(stderr, "%s in %-5s %s (the old vD)\n", pfx, name, value);
		}
		n = isa_gpr_sources(r, s, regs);
		for (int i = 0; i < n; i++) {
			isa_element(in, bias, ISA_EL_GPR + regs[i], name, value);
			fprintf(stderr, "%s in %-5s %s\n", pfx, name, value);
		}
		if (r.layout == IL_LOAD || r.layout == IL_STORE) {
			const uint32 off = (s.a ? in.gpr[s.a] : 0) + in.gpr[s.b] - win;
			if (off < ISA_WIN_SIZE) {
				isa_element(in, bias, ISA_EL_MEM + off / 16, name, value);
				fprintf(stderr, "%s in %-5s %s (ea +%03x)\n", pfx, name, value, off);
			}
		}
		fprintf(stderr, "%s in cr %08x xer %08x vscr %08x\n", pfx, in.cr, in.xer, in.vscr);
	}

	// The interpreter's result of an integer or FP row, checked against
	// what the row says the instruction may change: a fault in the test
	// (a wrong row or shape), or NULL
	const char *guard(const isa_row &r, const isa_shape &s, int imm, const isa_state &in, const isa_state &out)
	{
		bool w[32];
		isa_written(r, s, imm, in.xer, w);
		for (int i = 0; i < 32; i++)
			if (!w[i] && out.gpr[i] != in.gpr[i])
				return "a GPR it does not write changed";
		isa_ops o;
		isa_ext_ops(r, s, o);
		for (int i = 0; i < 32; i++)
			if (i != o.fd && out.fpr[i] != in.fpr[i])
				return "an FPR it does not write changed";
		if (memcmp(out.vr, in.vr, sizeof(in.vr)))
			return "a VR changed";
		if (!isa_writes_mem(r) && memcmp(out.mem, in.mem, sizeof(in.mem)))
			return "memory changed, and it does not store";
		if (r.layout == IL_TW || r.layout == IL_TWI) {
			const uint32 b = r.layout == IL_TW ? in.gpr[s.b] : (uint32)(int32)(int16)isa_edge16[imm];
			const bool taken = isa_trap_taken(s.d, in.gpr[s.a], b);
			if (out.exit != (taken ? ISA_EXIT_ILLEGAL : ISA_EXIT_END))
				return taken ? "it did not trap, and its condition holds" : "it trapped, and its condition does not hold";
			return NULL;
		}
		if (strcmp(r.name, "sc") == 0)
			return out.exit == ISA_EXIT_ILLEGAL ? NULL : "it did not step over itself as an illegal instruction";
		if (!isa_branch(r) && out.exit != ISA_EXIT_END)
			return "it did not end at the instruction after it";
		return NULL;
	}

	int coverage();
	int check_snan_loads(const bool *legs, uint32 code, uint32 win);
	int check_fp_records(const bool *legs, uint32 code);
	int check_fp_adjusted(const bool *legs, uint32 code);
	int check_fp_fprf(const bool *legs, uint32 code, uint32 win);
	int check_fpscr_moves(const bool *legs, uint32 code);
	int check_pk_switch(const bool *legs, uint32 code);
	int check_pk_enables(const bool *legs, uint32 code);
	int check_fp_chains(const bool *legs, uint32 code, uint32 win);
	int check_int_chains(const bool *legs, uint32 code);
	int main(const char *mode_name);
};

// Every decode-table entry has a row or a reason; every row decodes to
// its entry
int isa_tester::coverage()
{
	typedef sheepshaver_cpu::instr_info_t info;
	const std::vector<info> &tab = cpu->decode_table();
	const int n_rows = ISA_N(isa_rows);
	int covered = 0, excluded = 0, bad = 0;
	for (size_t i = 0; i < tab.size(); i++) {
		const info &ii = tab[i];
		bool has_row = false;
		for (int j = 0; j < n_rows && !has_row; j++)
			has_row = strcmp(isa_rows[j].name, ii.name) == 0;
		if (has_row) {
			covered++;
			continue;
		}
		const char *reason = NULL;
		for (int j = 0; j < ISA_N(isa_exclusions) && !reason; j++)
			if (strcmp(isa_exclusions[j].name, ii.name) == 0)
				reason = isa_exclusions[j].reason;
		if (reason) {
			excluded++;
			fprintf(stderr, "ISA-TEST: excluded %s: %s\n", ii.name, reason);
		} else {
			bad++;
			fprintf(stderr, "ISA-TEST: no row for %s, and no reason in isa_exclusions\n", ii.name);
		}
	}
	// Every routine's instruction, in every shape and with every
	// immediate, decodes to its row's entry
	for (int j = 0; j < n_rows; j++) {
		const isa_row &r = isa_rows[j];
		int n;
		const isa_shape *shapes = isa_layout_shapes(r.layout, &n);
		const int n_imm = isa_imm_count(r.imm);
		bool ok = true;
		for (int s = 0; s < n && ok; s++)
			for (int i = 0; i < n_imm && ok; i++) {
				const uint32 op = isa_encode(r, shapes[s], i);
				const info *ii = cpu->decode_entry(op);
				if (ii == NULL || strcmp(ii->name, r.name)) {
					bad++;
					ok = false;
					fprintf(stderr, "ISA-TEST: row %s, shape %s, imm %d: %08x decodes as %s\n", isa_row_key(r).c_str(),
							shapes[s].name, i, op, ii ? ii->name : "nothing");
				}
			}
	}
	fprintf(stderr, "ISA-TEST: coverage: %d of %d decode-table entries have rows (%d rows with the variants); "
			"%d excluded\n", covered, (int)tab.size(), n_rows, excluded);
	return bad;
}

static bool isa_read_lines(const char *path, isa_lines &out)
{
	FILE *f = fopen(path, "r");
	if (f == NULL)
		return false;
	char buf[256];
	while (fgets(buf, sizeof(buf), f)) {
		if (buf[0] == '#' || buf[0] == '\n' || buf[0] == '\r')
			continue;
		char row[64], cls[16], dig[20];
		int n;
		if (sscanf(buf, "%63s %15s %d %19s", row, cls, &n, dig) != 4 || strlen(dig) != 16) {
			fprintf(stderr, "ISA-TEST: %s: cannot read %s", path, buf);
			continue;
		}
		char hi[9];
		memcpy(hi, dig, 8);
		hi[8] = 0;
		isa_line l;
		l.ncases = n;
		l.digest = ((uint64)strtoul(hi, NULL, 16) << 32) | (uint32)strtoul(dig + 8, NULL, 16);
		out[std::string(row) + " " + cls] = l;
	}
	fclose(f);
	return true;
}

static bool isa_write_lines(const char *path, const isa_lines &lines)
{
	FILE *f = fopen(path, "w");
	if (f == NULL)
		return false;
	fprintf(f, "# SheepRazor: the recorded results of every instruction (tests/isa).\n"
			"# Recorded from the interpreter by tests/isa/run.sh record, and checked\n"
			"# by tests/isa/run.sh check. Each line: instruction[variant], input\n"
			"# class, number of cases, FNV-1a digest of the state after each case.\n");
	for (isa_lines::const_iterator i = lines.begin(); i != lines.end(); ++i)
		fprintf(f, "%s %d %08x%08x\n", i->first.c_str(), i->second.ncases,
				(uint32)(i->second.digest >> 32), (uint32)i->second.digest);
	return fclose(f) == 0;
}

static void isa_read_exceptions(const char *path, std::vector<isa_exception> &out)
{
	FILE *f = fopen(path, "r");
	if (f == NULL)
		return;
	char buf[512];
	while (fgets(buf, sizeof(buf), f)) {
		if (buf[0] == '#' || buf[0] == '\n' || buf[0] == '\r')
			continue;
		char row[64], cls[16], eng[64];
		int used = 0;
		if (sscanf(buf, "%63s %15s %63s %n", row, cls, eng, &used) < 3)
			continue;
		isa_exception e;
		e.row = row; e.cls = cls; e.engine = eng;
		e.reason = buf + used;
		while (!e.reason.empty() && (e.reason[e.reason.size() - 1] == '\n' || e.reason[e.reason.size() - 1] == '\r'))
			e.reason.erase(e.reason.size() - 1);
		e.used = false;
		out.push_back(e);
	}
	fclose(f);
}

// The exception for KEY ("ROW CLASS") on ENG ("HOST/LEG"), or NULL
static const isa_exception *isa_find_exception(std::vector<isa_exception> &exc, const std::string &key, const std::string &eng)
{
	const size_t sp = key.find(' ');
	const std::string row = key.substr(0, sp), cls = key.substr(sp + 1);
	for (size_t e = 0; e < exc.size(); e++)
		if (isa_glob_list(exc[e].row.c_str(), row.c_str()) && isa_glob_list(exc[e].cls.c_str(), cls.c_str())
			&& isa_glob_list(exc[e].engine.c_str(), eng.c_str())) {
			exc[e].used = true;
			return &exc[e];
		}
	return NULL;
}

static std::string isa_line_text(const isa_line &l)
{
	char buf[40];
	snprintf(buf, sizeof(buf), "%d %08x%08x", l.ncases, (uint32)(l.digest >> 32), (uint32)l.digest);
	return buf;
}

// Instructions of the routines that change nothing
#define ISA_OR(a) ((31u << 26) | ((a) << 21) | ((a) << 16) | ((a) << 11) | (444 << 1))
#define ISA_VOR(v) (ISA_V(1156) | ((v) << 21) | ((v) << 16) | ((v) << 11))
#define ISA_CROR(b) ((19u << 26) | ((b) << 21) | ((b) << 16) | ((b) << 11) | (449 << 1))
#define ISA_FMR(f) ((63u << 26) | ((f) << 21) | ((f) << 11) | (72 << 1))

// A routine's slot: filled with EXEC_RETURN; the op alone at +0x100, the
// long routine at +0x280, and for a branch, a stub 0x40 before and after
// each op
enum { ISA_SLOT = 0x400, ISA_ALONE = 0x100, ISA_LONG = 0x280 };

// lfs+mffs: lfs or lfsx of a signalling NaN, then mffs, on every leg. The
// load widens the word by its bits, keeping the NaN signalling, and changes
// no FPSCR bit (32-bit PowerPC Programming Environments Manual, section
// D.6), so mffs and the FPSCR afterwards give the FPSCR from before. The
// expected values are worked out here, not taken from the baseline. Also
// a check that a host-side test for the NaN leaves no host flag behind
// for the FPSCR. Returns the cases that fail.
int isa_tester::check_snan_loads(const bool *legs, uint32 code, uint32 win)
{
	static const uint32 snans[] = { 0x7f800001, 0xff800001, 0x7fa00000, 0xffbfffff };
	// Self-consistent: VX and FEX as their causes and enables say
	static const uint32 fpscrs[] = {
		0x00000000, 0x00000080, 0x000000f8, 0x82064001, 0xc2064008, 0xa1071003, 0xe1071083,
	};
	const uint32 ea = win + 0x40;
	const uint32 loads[2] = {
		(48u << 26) | (1 << 21) | (3 << 16),					// lfs f1,0(r3)
		(31u << 26) | (1 << 21) | (3 << 16) | (4 << 11) | (535 << 1),	// lfsx f1,r3,r4
	};
	const uint32 mffs = (63u << 26) | (2 << 21) | (583 << 1);	// mffs f2
	int failed = 0, n = 0;
	for (int li = 0; li < 2; li++) {
		// [load, mffs], and the same inside a longer block
		const uint32 alone = code, longer = code + ISA_LONG;
		for (uint32 a = 0; a < ISA_SLOT; a += 4)
			WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
		WriteMacInt32(alone, loads[li]);
		WriteMacInt32(alone + 4, mffs);
		const uint32 seq[] = { ISA_OR(3), ISA_FMR(1), loads[li], mffs, ISA_CROR(2), ISA_CROR(26) };
		for (int i = 0; i < ISA_N(seq); i++)
			WriteMacInt32(longer + 4 * i, seq[i]);
		flush();
		for (int l = 0; l < LEG_COUNT; l++) {
			if (!legs[l])
				continue;
			const bool lone = l == LEG_INTERP || l == LEG_JIT;
			const uint32 routine = lone ? alone : longer, end = routine + (lone ? 8 : 4 * ISA_N(seq));
			for (int s = 0; s < ISA_N(snans); s++)
				for (int f = 0; f < ISA_N(fpscrs); f++) {
					n++;
					select_jit(jit_avail && l >= LEG_JIT);
					for (int i = 0; i < 32; i++)
						cpu->fpr_dw(i) = 0x3ff0000000000000ULL + i;
					cpu->gpr(3) = li ? win : ea;
					cpu->gpr(4) = li ? ea - win : 0;
					cpu->fpscr() = fpscrs[f];
					fesetround(isa_fe_modes[fpscrs[f] & 3]);
					feclearexcept(FE_ALL_EXCEPT);
					WriteMacInt32(ea, snans[s]);
					cpu->execute(routine);
					const uint64 f1 = cpu->fpr_dw(1), f2 = cpu->fpr_dw(2);
					const uint32 after = cpu->fpscr();
					if (cpu->pc() == end && f1 == isa_s2d(snans[s]) && f2 == fpscrs[f] && after == fpscrs[f])
						continue;
					if (failed++ < 8)
						fprintf(stderr, "ISA-TEST: FAIL lfs+mffs %s, %s of %08x with fpscr %08x: f1 %08x%08x (want %08x%08x), "
								"mffs %08x%08x, fpscr after %08x, pc %08x (want %08x)\n",
								isa_leg_names[l], li ? "lfsx" : "lfs", snans[s], fpscrs[f],
								(uint32)(f1 >> 32), (uint32)f1, (uint32)(isa_s2d(snans[s]) >> 32), (uint32)isa_s2d(snans[s]),
								(uint32)(f2 >> 32), (uint32)f2, after, cpu->pc(), end);
				}
		}
	}
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: lfs+mffs: %d cases, %d fail\n", n, failed);
	return failed;
}

// fp-pairs: an inexact operation, then one that writes FR and FI over its
// or keeps them, then mffs, on every leg. The compiled code leaves out a
// record of FR and FI that a later operation overwrites, and calls the
// interpreter for the cases it does not compile; this checks the two
// together. Each leg must leave what the interpreter's leg leaves, and
// these bits as the 32-bit PowerPC Programming Environments Manual says:
// a zero divide or an invalid operation clears FR and FI, and with its
// enable set leaves frD as it was (3.3.6.1.1, Table 3-12; 3.3.6.1.2); a
// compare leaves FR and FI (3.3.6.1.1); XX stays from the first operation.
// Returns the cases that fail.
int isa_tester::check_fp_records(const bool *legs, uint32 code)
{
	const uint32 FX = 0x80000000, FEX = 0x40000000, VX = 0x20000000, ZX = 0x04000000, XX = 0x02000000,
		VXSNAN = 0x01000000, VXCVI = 0x00000100, FR = 0x00040000, FI = 0x00020000, FU = 0x00001000,
		VE = 0x80, ZE = 0x10;
	static const uint64 in[] = {
		0x3ff0000000000000ULL,	// f0 1 (frD's value before)
		0x3fd5555555555555ULL,	// f1 1/3
		0x4008000000000000ULL,	// f2 3
		0x0000000000000000ULL,	// f3 +0
		0x7ff0000000000001ULL,	// f4 signalling NaN
		0x7ff8000000000000ULL,	// f5 quiet NaN
		0x3ff0000000000000ULL,	// f6 1
	};
	#define ISA_FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
	const uint32 fadd = ISA_FA(63, 21, 7, 1, 2, 0);	// fadd f7,f1,f2: 3 + 1/3, inexact
	const uint32 fmul = ISA_FA(63, 25, 7, 1, 0, 2);	// fmul f7,f1,f2: 1 - 2^-54, rounded up to 1
	static const struct {
		bool mul;		// fmul first, else fadd
		uint32 second;	// into f0, or a compare into cr1
		uint32 set;		// bits the second sets (FX and VX worked out)
		bool keeps;		// keeps FR and FI from the first (a compare)
		uint64 result;	// f0 when not kept; for fctiwz, its low word
		const char *name;
	} pairs[] = {
		{ false, ISA_FA(63, 18, 0, 6, 3, 0), ZX, false, 0x7ff0000000000000ULL, "fadd, fdiv by 0" },
		{ false, ISA_FA(63, 21, 0, 1, 4, 0), VXSNAN, false, 0x7ff8000000000001ULL, "fadd, fadd of a signalling NaN" },
		{ false, ISA_FA(63, 21, 0, 6, 6, 0), 0, false, 0x4000000000000000ULL, "fadd, exact fadd" },
		{ false, ISA_FA(63, 15, 0, 0, 5, 0), VXCVI, false, 0x80000000ULL, "fadd, fctiwz of a quiet NaN" },
		{ true, (63u << 26) | (1 << 23) | (1 << 16) | (5 << 11), 0, true, 0, "fmul, fcmpu with a quiet NaN" },
		{ true, (63u << 26) | (1 << 23) | (1 << 16) | (4 << 11), VXSNAN, true, 0, "fmul, fcmpu with a signalling NaN" },
	};
	#undef ISA_FA
	const uint32 fpscrs[] = { 0, ZE, VE, VE | ZE };
	const uint32 mffs = (63u << 26) | (8 << 21) | (583 << 1);	// mffs f8
	int failed = 0, n = 0;
	for (int p = 0; p < ISA_N(pairs); p++) {
		const uint32 first = pairs[p].mul ? fmul : fadd;
		const uint32 alone = code, longer = code + ISA_LONG;
		for (uint32 a = 0; a < ISA_SLOT; a += 4)
			WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
		WriteMacInt32(alone, first);
		WriteMacInt32(alone + 4, pairs[p].second);
		WriteMacInt32(alone + 8, mffs);
		const uint32 seq[] = { ISA_OR(3), ISA_FMR(1), first, pairs[p].second, mffs, ISA_CROR(2), ISA_CROR(26) };
		for (int i = 0; i < ISA_N(seq); i++)
			WriteMacInt32(longer + 4 * i, seq[i]);
		flush();
		const bool cmp = pairs[p].keeps, cvt = pairs[p].set == VXCVI;
		for (int f = 0; f < ISA_N(fpscrs); f++) {
			uint64 ref_f0 = 0, ref_f8 = 0;
			uint32 ref_cr = 0;
			for (int l = 0; l < LEG_COUNT; l++) {
				if (!legs[l])
					continue;
				n++;
				const bool lone = l == LEG_INTERP || l == LEG_JIT;
				const uint32 routine = lone ? alone : longer, end = routine + (lone ? 12 : 4 * ISA_N(seq));
				select_jit(jit_avail && l >= LEG_JIT);
				for (int i = 0; i < 32; i++)
					cpu->fpr_dw(i) = i < ISA_N(in) ? in[i] : 0x3ff0000000000000ULL + i;
				cpu->gpr(3) = 0;
				cpu->cr().set(0);
				cpu->fpscr() = fpscrs[f];
				fesetround(isa_fe_modes[0]);
				feclearexcept(FE_ALL_EXCEPT);
				cpu->execute(routine);
				const uint64 f0 = cpu->fpr_dw(0), f8 = cpu->fpr_dw(8);
				const uint32 cr = cpu->cr().get(), after = cpu->fpscr();
				// The manual's bits
				const uint32 set = pairs[p].set;
				const bool invalid = (set & (VXSNAN | VXCVI)) != 0;
				const bool enabled = ((set & ZX) && (fpscrs[f] & ZE)) || (invalid && (fpscrs[f] & VE));
				uint32 want = XX | FX | set | (invalid ? VX : 0) | (enabled ? FEX : 0);
				if (cmp)
					want |= FR | FI;	// fmul's, rounded up
				const uint32 mask = FX | FEX | VX | ZX | XX | VXSNAN | VXCVI | FR | FI;
				bool ok = cpu->pc() == end && (after & mask) == want && (uint32)f8 == after;
				if (cmp)
					ok = ok && f0 == in[0] && ((cr >> 24) & 15) == 1 && (after & 0x0000f000) == FU;
				else if (enabled)
					ok = ok && f0 == in[0];
				else if (cvt)
					ok = ok && (uint32)f0 == (uint32)pairs[p].result;
				else
					ok = ok && f0 == pairs[p].result;
				// And the interpreter's leg, bit for bit
				if (l == LEG_INTERP) {
					ref_f0 = f0; ref_f8 = f8; ref_cr = cr;
				} else if (legs[LEG_INTERP])
					ok = ok && f0 == ref_f0 && f8 == ref_f8 && cr == ref_cr;
				if (ok)
					continue;
				if (failed++ < 8)
					fprintf(stderr, "ISA-TEST: FAIL fp-pairs %s, %s with fpscr %08x: f0 %08x%08x, fpscr %08x (want %08x in %08x), "
							"mffs %08x%08x, cr %08x, pc %08x (want %08x)\n",
							isa_leg_names[l], pairs[p].name, fpscrs[f], (uint32)(f0 >> 32), (uint32)f0, after, want, mask,
							(uint32)(f8 >> 32), (uint32)f8, cr, cpu->pc(), end);
			}
		}
	}
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: fp-pairs: %d cases, %d fail\n", n, failed);
	return failed;
}

// pk-switch: the stand-in for the pseudo-kernel below takes sc and its
// trap (NATIVE_PK_CALL) as the pseudo-kernel does when it switches
// contexts: it keeps the FPSCR it is given, does host FP work of its own
// and loads another FPSCR whole (pseudo_kernel.cpp, save_regs and
// load_regs)
static uint32 pk_switch_given, pk_switch_loads;
static void pk_switch_swap(powerpc_registers *r)
{
	pk_switch_given = r->fpscr;
	volatile double one = 1.0, three = 3.0;
	volatile double third = one / three;	// inexact, on the host
	(void)third;
	r->fpscr = pk_switch_loads;
	r->pc += 4;
}
static void pk_switch_trap(powerpc_registers *r) { pk_switch_swap(r); }
static bool pk_switch_syscall(powerpc_registers *r) { pk_switch_swap(r); return true; }

// pk-switch: an inexact fadd, then sc or the pseudo-kernel's trap, then
// mffs, an exact fadd, mffs and the inexact fadd again, on every leg. The
// FPSCR the stand-in is given must hold all of the first fadd's bits, as
// the interpreter leaves them after that fadd alone; the first mffs must
// read the FPSCR it loaded as it was, the second that FPSCR with no
// exception bit from the stand-in's host work and no FR or FI from the
// first fadd, and the last fadd must round as the loaded FPSCR's RN says.
// Returns the cases that fail.
int isa_tester::check_pk_switch(const bool *legs, uint32 code)
{
	#define ISA_FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
	const uint32 fadd_third = ISA_FA(63, 21, 7, 1, 2, 0);	// fadd f7,f1,f2: 3 + 1/3, inexact
	const uint32 fadd_two = ISA_FA(63, 21, 9, 3, 3, 0);		// fadd f9,f3,f3: 1 + 1, exact
	const uint32 fadd_again = ISA_FA(63, 21, 11, 1, 2, 0);	// fadd f11,f1,f2
	#undef ISA_FA
	const uint32 mffs8 = (63u << 26) | (8 << 21) | (583 << 1), mffs10 = (63u << 26) | (10 << 21) | (583 << 1);
	const uint64 third = 0x3fd5555555555555ULL, three = 0x4008000000000000ULL, one = 0x3ff0000000000000ULL;
	const uint32 FX = 0x80000000, XX = 0x02000000, FI = 0x00020000, FPRF_PLUS_NORMAL = 0x00004000;
	// Started with round to nearest and to minus infinity; the loaded
	// FPSCR rounds toward zero, and says the class of fadd_two's result
	const uint32 fpscrs[] = { 0x00000000, 0x00000003 };
	const uint32 loads = FPRF_PLUS_NORMAL | 1;
	// fadd_again toward zero. The sum is 3.33333333333333331483, between
	// ...aaa (3.33333333333333303727) and ...aab (3.33333333333333348136):
	// toward zero gives ...aaa, to nearest ...aab. A constant, as the
	// compiler may move a host addition past fesetround
	const uint64 want_again = 0x400aaaaaaaaaaaaaULL;
	const uint32 want_after = loads | FX | XX | FI;		// toward zero, so FR stays clear

	const NewWorldHooks *was = core_hooks::newworld;
	NewWorldHooks stand_in = *was;
	stand_in.trap = pk_switch_trap;
	stand_in.syscall = pk_switch_syscall;
	core_hooks::RegisterNewWorld(&stand_in);
	cpu->set_syscall_callback(pk_syscall);
	pk_switch_loads = loads;

	const struct { uint32 op; const char *name; } switches[] = {
		{ 0x44000002, "sc" },
		{ NativeOpcode(NATIVE_PK_CALL), "the trap" },
	};
	int failed = 0, n = 0;
	for (int w = 0; w < ISA_N(switches); w++) {
		const uint32 alone = code, longer = code + ISA_LONG;
		const uint32 core[] = { fadd_third, switches[w].op, mffs8, fadd_two, mffs10, fadd_again };
		for (int f = 0; f < ISA_N(fpscrs); f++) {
			// The first fadd's bits, from the interpreter with the fadd alone
			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			WriteMacInt32(alone, fadd_third);
			flush();
			select_jit(false);
			cpu->fpr_dw(1) = third;
			cpu->fpr_dw(2) = three;
			cpu->fpscr() = fpscrs[f];
			fesetround(isa_fe_modes[fpscrs[f] & 3]);
			feclearexcept(FE_ALL_EXCEPT);
			cpu->execute(alone);
			const uint32 want_given = cpu->fpscr();

			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			for (int i = 0; i < ISA_N(core); i++)
				WriteMacInt32(alone + 4 * i, core[i]);
			uint32 p = longer;
			WriteMacInt32(p, ISA_OR(3)); p += 4;
			WriteMacInt32(p, ISA_FMR(1)); p += 4;
			for (int i = 0; i < ISA_N(core); i++, p += 4)
				WriteMacInt32(p, core[i]);
			WriteMacInt32(p, ISA_CROR(2)); p += 4;
			WriteMacInt32(p, ISA_CROR(26)); p += 4;
			const uint32 longer_end = p;
			flush();
			for (int l = 0; l < LEG_COUNT; l++) {
				if (!legs[l])
					continue;
				n++;
				const bool lone = l == LEG_INTERP || l == LEG_JIT;
				const uint32 routine = lone ? alone : longer, end = lone ? alone + 4 * ISA_N(core) : longer_end;
				select_jit(jit_avail && l >= LEG_JIT);
				for (int i = 0; i < 32; i++)
					cpu->fpr_dw(i) = 0x3ff0000000000000ULL + i;
				cpu->fpr_dw(1) = third;
				cpu->fpr_dw(2) = three;
				cpu->fpr_dw(3) = one;
				cpu->gpr(3) = 0;
				cpu->fpscr() = fpscrs[f];
				fesetround(isa_fe_modes[fpscrs[f] & 3]);
				feclearexcept(FE_ALL_EXCEPT);
				pk_switch_given = 0xdeadbeef;
				cpu->execute(routine);
				const uint32 f8 = (uint32)cpu->fpr_dw(8), f10 = (uint32)cpu->fpr_dw(10), after = cpu->fpscr();
				const uint64 f11 = cpu->fpr_dw(11);
				if (cpu->pc() == end && pk_switch_given == want_given && f8 == loads && f10 == loads
					&& f11 == want_again && after == want_after)
					continue;
				if (failed++ < 8)
					fprintf(stderr, "ISA-TEST: FAIL pk-switch %s, %s with fpscr %08x: given %08x (want %08x), "
							"mffs %08x then %08x (want %08x), fadd toward zero %08x%08x (want %08x%08x), "
							"fpscr after %08x (want %08x), pc %08x (want %08x)\n",
							isa_leg_names[l], switches[w].name, fpscrs[f], pk_switch_given, want_given,
							f8, f10, loads, (uint32)(f11 >> 32), (uint32)f11, (uint32)(want_again >> 32), (uint32)want_again,
							after, want_after, cpu->pc(), end);
			}
		}
	}
	cpu->set_syscall_callback(NULL);	// no pseudo-kernel here: sc is illegal (the sc row)
	core_hooks::RegisterNewWorld(was);
	fesetround(isa_fe_modes[0]);
	feclearexcept(FE_ALL_EXCEPT);
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: pk-switch: %d cases, %d fail\n", n, failed);
	return failed;
}

// pk-enables: the FP arithmetic of a block decoded while FPSCR[OE] and
// FPSCR[UE] are clear leaves out its test of them (powerpc_cpu::
// fp_enables_set): a switch of context that loads an FPSCR with one of
// them set, and an mtfsf that sets one, must drop that block. Each
// routine runs twice on each leg without a flush between: first with the
// switch (or the mtfsf, from f7) loading 0, which decodes the blocks
// after it for OE and UE clear, then loading OE or UE alone. Each fmul
// after the switch or the mtfsf (in its block and in the next) must then
// give the result adjusted for the enabled exception, as an fmul alone
// does from that FPSCR, and the FPSCR after must be what two fmuls alone
// leave. Overflow for OE, an exact underflow for UE (a denormal
// with UE clear). Returns the cases that fail.
int isa_tester::check_pk_enables(const bool *legs, uint32 code)
{
	#define ISA_FM(d, a, c) ((63u << 26) | ((d) << 21) | ((a) << 16) | ((c) << 6) | (25 << 1))
	const uint32 fmul5 = ISA_FM(5, 1, 3), fmul6 = ISA_FM(6, 1, 3);
	#undef ISA_FM
	const uint32 mtfsf7 = (63u << 26) | (0xff << 17) | (7 << 11) | (711 << 1);	// mtfsf 0xff,f7
	const uint32 b_next = 0x48000004;											// b .+4: ends the block
	const struct { uint32 enable; uint64 a, c; const char *name; } kinds[] = {
		{ PPC_FPSCR_OE, 0x7e70000000000000ULL, 0x4630000000000000ULL, "OE" },	// 2^1000 * 2^100
		{ PPC_FPSCR_UE, 0x0170000000000000ULL, 0x3cd0000000000000ULL, "UE" },	// 2^-1000 * 2^-50
	};
	const struct { uint32 op; const char *name; } switches[] = {
		{ 0x44000002, "sc" },
		{ NativeOpcode(NATIVE_PK_CALL), "the trap" },
		{ mtfsf7, "mtfsf" },
	};

	const NewWorldHooks *was = core_hooks::newworld;
	NewWorldHooks stand_in = *was;
	stand_in.trap = pk_switch_trap;
	stand_in.syscall = pk_switch_syscall;
	core_hooks::RegisterNewWorld(&stand_in);
	cpu->set_syscall_callback(pk_syscall);

	int failed = 0, n = 0;
	for (int k = 0; k < ISA_N(kinds); k++) {
		// What an fmul alone gives from each FPSCR, on the interpreter, and
		// the FPSCR two leave
		uint64 want_f[2];
		uint32 want_two[2];
		for (int e = 0; e < 2; e++) {
			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			WriteMacInt32(code, fmul6);
			flush();
			select_jit(false);
			cpu->fpr_dw(1) = kinds[k].a;
			cpu->fpr_dw(3) = kinds[k].c;
			cpu->fpscr() = e ? kinds[k].enable : 0;
			fesetround(isa_fe_modes[0]);
			feclearexcept(FE_ALL_EXCEPT);
			cpu->execute(code);
			want_f[e] = cpu->fpr_dw(6);
			cpu->execute(code);
			want_two[e] = cpu->fpscr();
		}
		if (want_f[0] == want_f[1]) {
			fprintf(stderr, "ISA-TEST: TEST FAULT: pk-enables %s: fmul gives %08x%08x with %s set and clear\n",
					kinds[k].name, (uint32)(want_f[0] >> 32), (uint32)want_f[0], kinds[k].name);
			failed++;
			continue;
		}

		for (int w = 0; w < ISA_N(switches); w++) {
			const bool by_mtfsf = switches[w].op == mtfsf7;
			const uint32 alone = code, longer = code + ISA_LONG;
			const uint32 core[] = { fmul5, switches[w].op, by_mtfsf ? fmul5 : fmul6, b_next, fmul6 };
			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			for (int i = 0; i < ISA_N(core); i++)
				WriteMacInt32(alone + 4 * i, core[i]);
			uint32 p = longer;
			WriteMacInt32(p, ISA_OR(3)); p += 4;
			for (int i = 0; i < ISA_N(core); i++, p += 4)
				WriteMacInt32(p, core[i]);
			WriteMacInt32(p, ISA_CROR(2)); p += 4;
			const uint32 longer_end = p;
			for (int l = 0; l < LEG_COUNT; l++) {
				if (!legs[l])
					continue;
				const bool lone = l == LEG_INTERP || l == LEG_JIT;
				const uint32 routine = lone ? alone : longer, end = lone ? alone + 4 * ISA_N(core) : longer_end;
				flush();
				select_jit(jit_avail && l >= LEG_JIT);
				for (int e = 0; e < 2; e++) {
					n++;
					const uint32 loads = e ? kinds[k].enable : 0;
					for (int i = 0; i < 32; i++)
						cpu->fpr_dw(i) = 0x3ff0000000000000ULL + i;
					cpu->fpr_dw(1) = kinds[k].a;
					cpu->fpr_dw(3) = kinds[k].c;
					cpu->fpr_dw(7) = loads;
					cpu->gpr(3) = 0;
					cpu->fpscr() = 0;
					fesetround(isa_fe_modes[0]);
					feclearexcept(FE_ALL_EXCEPT);
					pk_switch_loads = loads;
					cpu->execute(routine);
					// After the switch, fmul5 (mtfsf) or fmul6, then fmul6
					const uint64 f5 = cpu->fpr_dw(5), f6 = cpu->fpr_dw(6);
					const uint32 after = cpu->fpscr(), want_after = want_two[e];
					// Before the switch, fmul5 ran from 0; after an mtfsf, from loads
					const uint64 want5 = by_mtfsf ? want_f[e] : want_f[0];
					if (cpu->pc() == end && f5 == want5 && f6 == want_f[e] && after == want_after)
						continue;
					if (failed++ < 8)
						fprintf(stderr, "ISA-TEST: FAIL pk-enables %s, %s loading %08x (run %d): f5 %08x%08x (want %08x%08x), "
								"f6 %08x%08x (want %08x%08x), fpscr after %08x (want %08x), pc %08x (want %08x)\n",
								isa_leg_names[l], switches[w].name, loads, e + 1,
								(uint32)(f5 >> 32), (uint32)f5, (uint32)(want5 >> 32), (uint32)want5,
								(uint32)(f6 >> 32), (uint32)f6, (uint32)(want_f[e] >> 32), (uint32)want_f[e],
								after, want_after, cpu->pc(), end);
				}
			}
		}
	}
	cpu->set_syscall_callback(NULL);	// no pseudo-kernel here: sc is illegal (the sc row)
	core_hooks::RegisterNewWorld(was);
	fesetround(isa_fe_modes[0]);
	feclearexcept(FE_ALL_EXCEPT);
	cpu->fpscr() = 0;
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: pk-enables: %d cases, %d fail\n", n, failed);
	return failed;
}

// fp-adjusted: an arithmetic instruction or frsp whose result overflows
// with OE set or is tiny with UE set, then mffs, on every leg. The 32-bit
// PowerPC Programming Environments Manual gives the result: its exponent
// adjusted by 1536 (double precision) or 192 (single precision and frsp),
// with OX or UX, FEX, FPRF a normal number of the result's sign, and XX,
// FI and FR for how the adjusted result was rounded (Table 3-14, p. 3-41;
// section 3.3.6.2.2 and Table 3-16, pp. 3-42 and 3-43; section 3.3.6.2.3;
// frsp, section D.4.1). frD is f0, which holds 1 before; frA, frB and frC
// are f1, f2 and f3. Each row runs with Rc clear and set (CR1 is FPSCR[0-3]),
// and again with OX or UX already set, where FX is set only by a new XX.
// Each leg must also leave what the interpreter's leg leaves, bit for bit.
// Returns the cases that fail.
int isa_tester::check_fp_adjusted(const bool *legs, uint32 code)
{
	const uint32 FX = 0x80000000, OX = 0x10000000, UX = 0x08000000, XX = 0x02000000, OE = 0x40;
	static const struct {
		uint32 op, before;		// the instruction with Rc clear; the FPSCR before
		uint64 a, b, c;			// f1, f2, f3
		uint64 result;			// f0
		uint32 after;			// the FPSCR
		const char *name;
	} rows[] = {
		// Overflow, OE set
		{ 0xfc0100f2, 0x40, 0x7e70000000000000ULL, 0, 0x4630000000000000ULL, 0x24b0000000000000ULL, 0xd0004040, "fmul 2^1100" },
		{ 0xfc0100f2, 0x41, 0x7e70000000000000ULL, 0, 0x4630000000000000ULL, 0x24b0000000000000ULL, 0xd0004041, "fmul 2^1100, toward zero" },
		{ 0xfc0100f2, 0x42, 0xfe70000000000000ULL, 0, 0x4630000000000000ULL, 0xa4b0000000000000ULL, 0xd0008042, "fmul -2^1100, toward +inf" },
		{ 0xfc01102a, 0x40, 0x7fe8000000000000ULL, 0x7fe8000000000000ULL, 0, 0x1ff8000000000000ULL, 0xd0004040, "fadd 1.5*2^1024" },
		{ 0xfc011028, 0x40, 0x7fe8000000000000ULL, 0xffe8000000000000ULL, 0, 0x1ff8000000000000ULL, 0xd0004040, "fsub 1.5*2^1024" },
		{ 0xfc011024, 0x40, 0x7e70000000000000ULL, 0x39c8000000000000ULL, 0, 0x2495555555555555ULL, 0xd2024040, "fdiv 2^1100/3" },
		{ 0xfc0110fa, 0x40, 0x7e70000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0x24b0000000000000ULL, 0xd2024040, "fmadd 2^1100+1" },
		{ 0xfc0110f8, 0x40, 0x7e70000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0x24b0000000000000ULL, 0xd2064040, "fmsub 2^1100-1" },
		{ 0xfc0110fe, 0x40, 0x7e70000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0xa4b0000000000000ULL, 0xd2028040, "fnmadd 2^1100+1" },
		{ 0xfc0110fc, 0x40, 0x7e70000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0xa4b0000000000000ULL, 0xd2068040, "fnmsub 2^1100-1" },
		{ 0xec0100f2, 0x40, 0x4630000000000000ULL, 0, 0x4630000000000000ULL, 0x4070000000000000ULL, 0xd0004040, "fmuls 2^200" },
		{ 0xec01102a, 0x40, 0x47e8000000000000ULL, 0x47e8000000000000ULL, 0, 0x3bf8000000000000ULL, 0xd0004040, "fadds 1.5*2^128" },
		{ 0xec011024, 0x40, 0x4630000000000000ULL, 0x39c8000000000000ULL, 0, 0x4055555560000000ULL, 0xd2064040, "fdivs 2^200/3" },
		{ 0xec0110fa, 0x40, 0x4630000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0x4070000000000000ULL, 0xd2024040, "fmadds 2^200+1" },
		{ 0xfc001018, 0x40, 0, 0x4c70000000000000ULL, 0, 0x4070000000000000ULL, 0xd0004040, "frsp 2^200" },
		{ 0xfc001018, 0x40, 0, 0x4c7fffffffffffffULL, 0, 0x4080000000000000ULL, 0xd2064040, "frsp just below 2^201" },
		{ 0xec011028, 0x40, 0x47e8000000000000ULL, 0xc7e8000000000000ULL, 0, 0x3bf8000000000000ULL, 0xd0004040, "fsubs 1.5*2^128" },
		{ 0xec0110f8, 0x40, 0x4630000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0x4070000000000000ULL, 0xd2064040, "fmsubs 2^200-1" },
		{ 0xec0110fe, 0x40, 0x4630000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0xc070000000000000ULL, 0xd2028040, "fnmadds 2^200+1" },
		{ 0xec0110fc, 0x40, 0x4630000000000000ULL, 0x3ff0000000000000ULL, 0x4630000000000000ULL, 0xc070000000000000ULL, 0xd2068040, "fnmsubs 2^200-1" },
		{ 0xec0100f2, 0x41, 0x4630000000000000ULL, 0, 0x4630000000000000ULL, 0x4070000000000000ULL, 0xd0004041, "fmuls 2^200, toward zero" },
		// frsp still out of a single's range once adjusted: the result in
		// double format (section D.4.1)
		{ 0xfc001018, 0x40, 0, 0x7e70000000000000ULL, 0, 0x7270000000000000ULL, 0xd0004040, "frsp 2^1000" },
		{ 0xfc001018, 0x41, 0, 0x7e70000000000000ULL, 0, 0x7270000000000000ULL, 0xd0004041, "frsp 2^1000, toward zero" },
		{ 0xfc001018, 0x40, 0, 0x7e7fffffffffffffULL, 0, 0x7280000000000000ULL, 0xd2064040, "frsp just below 2^1001" },
		// Tiny, UE set
		{ 0xfc0100f2, 0x20, 0x0170000000000000ULL, 0, 0x39b0000000000000ULL, 0x5b30000000000000ULL, 0xc8004020, "fmul 2^-1100" },
		{ 0xfc011024, 0x20, 0x0170000000000000ULL, 0x4648000000000000ULL, 0, 0x5b15555555555555ULL, 0xca024020, "fdiv 2^-1100/3" },
		{ 0xfc01102a, 0x20, 0x0010000000000001ULL, 0x8010000000000000ULL, 0, 0x5cd0000000000000ULL, 0xc8004020, "fadd to 2^-1074, exact" },
		{ 0xfc011028, 0x20, 0x0010000000000001ULL, 0x0010000000000000ULL, 0, 0x5cd0000000000000ULL, 0xc8004020, "fsub to 2^-1074, exact" },
		{ 0xfc0100f2, 0x20, 0x3fefffffffffffffULL, 0, 0x0010000000000000ULL, 0x600fffffffffffffULL, 0xc8004020, "fmul tiny before rounding" },
		{ 0xfc0110fa, 0x20, 0x0170000000000000ULL, 0x0000000000000001ULL, 0x39b0000000000000ULL, 0x5cd0000004000000ULL, 0xc8004020, "fmadd with a denormal addend" },
		{ 0xec0100f2, 0x20, 0x39b0000000000000ULL, 0, 0x39b0000000000000ULL, 0x3f70000000000000ULL, 0xc8004020, "fmuls 2^-200" },
		{ 0xec011024, 0x20, 0x39b0000000000000ULL, 0x4648000000000000ULL, 0, 0x3f55555560000000ULL, 0xca064020, "fdivs 2^-100/3" },
		{ 0xec011028, 0x20, 0x3810000020000000ULL, 0x3810000000000000ULL, 0, 0x42a0000000000000ULL, 0xc8004020, "fsubs to 2^-149, exact" },
		{ 0xfc001018, 0x20, 0, 0x3370000000000000ULL, 0, 0x3f70000000000000ULL, 0xc8004020, "frsp 2^-200" },
		{ 0xfc001018, 0x20, 0, 0x380fffffffffffffULL, 0, 0x4410000000000000ULL, 0xca064020, "frsp just below 2^-126" },
		{ 0xec01102a, 0x20, 0x3810000020000000ULL, 0xb810000000000000ULL, 0, 0x42a0000000000000ULL, 0xc8004020, "fadds to 2^-149, exact" },
		{ 0xec0110fa, 0x20, 0x39b0000000000000ULL, 0x36a0000000000000ULL, 0x39b0000000000000ULL, 0x42a0000000000000ULL, 0xca024020, "fmadds with a denormal addend" },
		{ 0xfc001018, 0x20, 0, 0x0170000000000000ULL, 0, 0x0d70000000000000ULL, 0xc8004020, "frsp 2^-1000" },
		{ 0xfc001018, 0x20, 0, 0x017fffffffffffffULL, 0, 0x0d80000000000000ULL, 0xca064020, "frsp just below 2^-999" },
		{ 0xfc001018, 0x20, 0, 0x0000000000000003ULL, 0, 0x08e8000000000000ULL, 0xc8004020, "frsp of a double's denormal" },
	};
	// A zero addend, of either sign: the exact result, (frA)*(frC) + (frB)
	// or - (frB), is the product, so frD is the product adjusted and rounded
	// once, whatever the zero's sign (the fmadd family's pages; Tables 3-14
	// and 3-16). Each row runs with +0 and with -0 in frB, in each rounding
	// mode; the results and FPSCRs are by FPSCR[RN]. Products exact, halfway
	// between two numbers once adjusted (the even one below, and above), a
	// negative one of each, and neither; then single precision's forms (u is
	// an ulp of 1: 2^-52, and 2^-23 for the single forms).
	static const struct {
		uint32 op, enable;		// the instruction with Rc clear; OE or UE
		uint64 a, c;			// f1, f3
		uint64 result[4];		// f0, by RN
		uint32 after[4];		// the FPSCR, by RN
		const char *name;
	} zero_rows[] = {
		{ 0xfc0110fa, 0x40, 0x7e70000000000000ULL, 0x4630000000000000ULL,
		  { 0x24b0000000000000ULL, 0x24b0000000000000ULL, 0x24b0000000000000ULL, 0x24b0000000000000ULL },
		  { 0xd0004040, 0xd0004041, 0xd0004042, 0xd0004043 }, "fmadd 2^1000*2^100, exact" },
		{ 0xfc0110f8, 0x40, 0x7e70000000000000ULL, 0x4630000000000000ULL,
		  { 0x24b0000000000000ULL, 0x24b0000000000000ULL, 0x24b0000000000000ULL, 0x24b0000000000000ULL },
		  { 0xd0004040, 0xd0004041, 0xd0004042, 0xd0004043 }, "fmsub 2^1000*2^100, exact" },
		{ 0xfc0110fe, 0x40, 0x7e70000000000000ULL, 0x4630000000000000ULL,
		  { 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL },
		  { 0xd0008040, 0xd0008041, 0xd0008042, 0xd0008043 }, "fnmadd 2^1000*2^100, exact" },
		{ 0xfc0110fc, 0x40, 0x7e70000000000000ULL, 0x4630000000000000ULL,
		  { 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL },
		  { 0xd0008040, 0xd0008041, 0xd0008042, 0xd0008043 }, "fnmsub 2^1000*2^100, exact" },
		{ 0xfc0110fa, 0x20, 0x1a70000000000000ULL, 0x1a70000000000000ULL,
		  { 0x54f0000000000000ULL, 0x54f0000000000000ULL, 0x54f0000000000000ULL, 0x54f0000000000000ULL },
		  { 0xc8004020, 0xc8004021, 0xc8004022, 0xc8004023 }, "fmadd 2^-600*2^-600, exact" },
		{ 0xfc0110f8, 0x20, 0x1a70000000000000ULL, 0x1a70000000000000ULL,
		  { 0x54f0000000000000ULL, 0x54f0000000000000ULL, 0x54f0000000000000ULL, 0x54f0000000000000ULL },
		  { 0xc8004020, 0xc8004021, 0xc8004022, 0xc8004023 }, "fmsub 2^-600*2^-600, exact" },
		{ 0xfc0110fe, 0x20, 0x1a70000000000000ULL, 0x1a70000000000000ULL,
		  { 0xd4f0000000000000ULL, 0xd4f0000000000000ULL, 0xd4f0000000000000ULL, 0xd4f0000000000000ULL },
		  { 0xc8008020, 0xc8008021, 0xc8008022, 0xc8008023 }, "fnmadd 2^-600*2^-600, exact" },
		{ 0xfc0110fc, 0x20, 0x1a70000000000000ULL, 0x1a70000000000000ULL,
		  { 0xd4f0000000000000ULL, 0xd4f0000000000000ULL, 0xd4f0000000000000ULL, 0xd4f0000000000000ULL },
		  { 0xc8008020, 0xc8008021, 0xc8008022, 0xc8008023 }, "fnmsub 2^-600*2^-600, exact" },
		{ 0xfc0110fa, 0x40, 0x7e70000000000003ULL, 0x4638000000000000ULL,
		  { 0x24b8000000000004ULL, 0x24b8000000000004ULL, 0x24b8000000000005ULL, 0x24b8000000000004ULL },
		  { 0xd2024040, 0xd2024041, 0xd2064042, 0xd2024043 }, "fmadd (1+3u)2^1000*1.5*2^100, a tie, even below" },
		{ 0xfc0110fa, 0x40, 0x7e70000000000001ULL, 0x4638000000000000ULL,
		  { 0x24b8000000000002ULL, 0x24b8000000000001ULL, 0x24b8000000000002ULL, 0x24b8000000000001ULL },
		  { 0xd2064040, 0xd2024041, 0xd2064042, 0xd2024043 }, "fmadd (1+u)2^1000*1.5*2^100, a tie, even above" },
		{ 0xfc0110f8, 0x40, 0x7e70000000000003ULL, 0x4638000000000000ULL,
		  { 0x24b8000000000004ULL, 0x24b8000000000004ULL, 0x24b8000000000005ULL, 0x24b8000000000004ULL },
		  { 0xd2024040, 0xd2024041, 0xd2064042, 0xd2024043 }, "fmsub (1+3u)2^1000*1.5*2^100, a tie, even below" },
		{ 0xfc0110f8, 0x40, 0x7e70000000000001ULL, 0x4638000000000000ULL,
		  { 0x24b8000000000002ULL, 0x24b8000000000001ULL, 0x24b8000000000002ULL, 0x24b8000000000001ULL },
		  { 0xd2064040, 0xd2024041, 0xd2064042, 0xd2024043 }, "fmsub (1+u)2^1000*1.5*2^100, a tie, even above" },
		{ 0xfc0110fe, 0x40, 0x7e70000000000003ULL, 0x4638000000000000ULL,
		  { 0xa4b8000000000004ULL, 0xa4b8000000000004ULL, 0xa4b8000000000005ULL, 0xa4b8000000000004ULL },
		  { 0xd2028040, 0xd2028041, 0xd2068042, 0xd2028043 }, "fnmadd (1+3u)2^1000*1.5*2^100, a tie, even below" },
		{ 0xfc0110fe, 0x40, 0x7e70000000000001ULL, 0x4638000000000000ULL,
		  { 0xa4b8000000000002ULL, 0xa4b8000000000001ULL, 0xa4b8000000000002ULL, 0xa4b8000000000001ULL },
		  { 0xd2068040, 0xd2028041, 0xd2068042, 0xd2028043 }, "fnmadd (1+u)2^1000*1.5*2^100, a tie, even above" },
		{ 0xfc0110fc, 0x40, 0x7e70000000000003ULL, 0x4638000000000000ULL,
		  { 0xa4b8000000000004ULL, 0xa4b8000000000004ULL, 0xa4b8000000000005ULL, 0xa4b8000000000004ULL },
		  { 0xd2028040, 0xd2028041, 0xd2068042, 0xd2028043 }, "fnmsub (1+3u)2^1000*1.5*2^100, a tie, even below" },
		{ 0xfc0110fc, 0x40, 0x7e70000000000001ULL, 0x4638000000000000ULL,
		  { 0xa4b8000000000002ULL, 0xa4b8000000000001ULL, 0xa4b8000000000002ULL, 0xa4b8000000000001ULL },
		  { 0xd2068040, 0xd2028041, 0xd2068042, 0xd2028043 }, "fnmsub (1+u)2^1000*1.5*2^100, a tie, even above" },
		{ 0xfc0110fa, 0x20, 0x1a70000000000003ULL, 0x1a78000000000000ULL,
		  { 0x54f8000000000004ULL, 0x54f8000000000004ULL, 0x54f8000000000005ULL, 0x54f8000000000004ULL },
		  { 0xca024020, 0xca024021, 0xca064022, 0xca024023 }, "fmadd (1+3u)2^-600*1.5*2^-600, a tie, even below" },
		{ 0xfc0110fa, 0x20, 0x1a70000000000001ULL, 0x1a78000000000000ULL,
		  { 0x54f8000000000002ULL, 0x54f8000000000001ULL, 0x54f8000000000002ULL, 0x54f8000000000001ULL },
		  { 0xca064020, 0xca024021, 0xca064022, 0xca024023 }, "fmadd (1+u)2^-600*1.5*2^-600, a tie, even above" },
		{ 0xfc0110f8, 0x20, 0x1a70000000000003ULL, 0x1a78000000000000ULL,
		  { 0x54f8000000000004ULL, 0x54f8000000000004ULL, 0x54f8000000000005ULL, 0x54f8000000000004ULL },
		  { 0xca024020, 0xca024021, 0xca064022, 0xca024023 }, "fmsub (1+3u)2^-600*1.5*2^-600, a tie, even below" },
		{ 0xfc0110f8, 0x20, 0x1a70000000000001ULL, 0x1a78000000000000ULL,
		  { 0x54f8000000000002ULL, 0x54f8000000000001ULL, 0x54f8000000000002ULL, 0x54f8000000000001ULL },
		  { 0xca064020, 0xca024021, 0xca064022, 0xca024023 }, "fmsub (1+u)2^-600*1.5*2^-600, a tie, even above" },
		{ 0xfc0110fe, 0x20, 0x1a70000000000003ULL, 0x1a78000000000000ULL,
		  { 0xd4f8000000000004ULL, 0xd4f8000000000004ULL, 0xd4f8000000000005ULL, 0xd4f8000000000004ULL },
		  { 0xca028020, 0xca028021, 0xca068022, 0xca028023 }, "fnmadd (1+3u)2^-600*1.5*2^-600, a tie, even below" },
		{ 0xfc0110fe, 0x20, 0x1a70000000000001ULL, 0x1a78000000000000ULL,
		  { 0xd4f8000000000002ULL, 0xd4f8000000000001ULL, 0xd4f8000000000002ULL, 0xd4f8000000000001ULL },
		  { 0xca068020, 0xca028021, 0xca068022, 0xca028023 }, "fnmadd (1+u)2^-600*1.5*2^-600, a tie, even above" },
		{ 0xfc0110fc, 0x20, 0x1a70000000000003ULL, 0x1a78000000000000ULL,
		  { 0xd4f8000000000004ULL, 0xd4f8000000000004ULL, 0xd4f8000000000005ULL, 0xd4f8000000000004ULL },
		  { 0xca028020, 0xca028021, 0xca068022, 0xca028023 }, "fnmsub (1+3u)2^-600*1.5*2^-600, a tie, even below" },
		{ 0xfc0110fc, 0x20, 0x1a70000000000001ULL, 0x1a78000000000000ULL,
		  { 0xd4f8000000000002ULL, 0xd4f8000000000001ULL, 0xd4f8000000000002ULL, 0xd4f8000000000001ULL },
		  { 0xca068020, 0xca028021, 0xca068022, 0xca028023 }, "fnmsub (1+u)2^-600*1.5*2^-600, a tie, even above" },
		{ 0xfc0110fa, 0x40, 0xfe70000000000000ULL, 0x4630000000000000ULL,
		  { 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL, 0xa4b0000000000000ULL },
		  { 0xd0008040, 0xd0008041, 0xd0008042, 0xd0008043 }, "fmadd -2^1000*2^100, exact" },
		{ 0xfc0110f8, 0x20, 0x9a70000000000003ULL, 0x1a78000000000000ULL,
		  { 0xd4f8000000000004ULL, 0xd4f8000000000004ULL, 0xd4f8000000000004ULL, 0xd4f8000000000005ULL },
		  { 0xca028020, 0xca028021, 0xca028022, 0xca068023 }, "fmsub -(1+3u)2^-600*1.5*2^-600, a tie, even below" },
		{ 0xfc0110fa, 0x40, 0x7e70000000000001ULL, 0x7e70000000000001ULL,
		  { 0x5cf0000000000002ULL, 0x5cf0000000000002ULL, 0x5cf0000000000003ULL, 0x5cf0000000000002ULL },
		  { 0xd2024040, 0xd2024041, 0xd2064042, 0xd2024043 }, "fmadd (1+u)2^1000*(1+u)2^1000" },
		{ 0xfc0110fe, 0x20, 0x9a70000000000001ULL, 0x1a70000000000001ULL,
		  { 0x54f0000000000002ULL, 0x54f0000000000002ULL, 0x54f0000000000002ULL, 0x54f0000000000003ULL },
		  { 0xca024020, 0xca024021, 0xca024022, 0xca064023 }, "fnmadd -(1+u)2^-600*(1+u)2^-600" },
		{ 0xec0110fa, 0x40, 0x4638000000000000ULL, 0x4630000000000000ULL,
		  { 0x4078000000000000ULL, 0x4078000000000000ULL, 0x4078000000000000ULL, 0x4078000000000000ULL },
		  { 0xd0004040, 0xd0004041, 0xd0004042, 0xd0004043 }, "fmadds 1.5*2^100*2^100, exact" },
		{ 0xec0110f8, 0x20, 0x39b8000000000000ULL, 0x39b0000000000000ULL,
		  { 0x3f78000000000000ULL, 0x3f78000000000000ULL, 0x3f78000000000000ULL, 0x3f78000000000000ULL },
		  { 0xc8004020, 0xc8004021, 0xc8004022, 0xc8004023 }, "fmsubs 1.5*2^-100*2^-100, exact" },
		{ 0xec0110fe, 0x40, 0x4630000020000000ULL, 0x4638000000000000ULL,
		  { 0xc078000040000000ULL, 0xc078000020000000ULL, 0xc078000040000000ULL, 0xc078000020000000ULL },
		  { 0xd2068040, 0xd2028041, 0xd2068042, 0xd2028043 }, "fnmadds (1+u)2^100*1.5*2^100, a tie, even above" },
		{ 0xec0110fc, 0x20, 0x39b0000060000000ULL, 0x39b8000000000000ULL,
		  { 0xbf78000080000000ULL, 0xbf78000080000000ULL, 0xbf780000a0000000ULL, 0xbf78000080000000ULL },
		  { 0xca028020, 0xca028021, 0xca068022, 0xca028023 }, "fnmsubs (1+3u)2^-100*1.5*2^-100, a tie, even below" },
	};
	const uint32 mffs = (63u << 26) | (8 << 21) | (583 << 1);	// mffs f8
	int failed = 0, n = 0;
	// One row: OP with Rc clear and set, alone and in a block, with the
	// FPSCR BEFORE and again with OX or UX already set, on every leg
	auto run = [&](uint32 op0, uint32 before0, uint64 fa, uint64 fb, uint64 fc, uint64 result, uint32 after0,
				   const char *name, const char *how) {
		for (int rc = 0; rc < 2; rc++) {
			const uint32 op = op0 | rc;
			const uint32 alone = code, longer = code + ISA_LONG;
			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			WriteMacInt32(alone, op);
			WriteMacInt32(alone + 4, mffs);
			const uint32 seq[] = { ISA_OR(3), ISA_FMR(1), op, mffs, ISA_CROR(2), ISA_CROR(26) };
			for (int i = 0; i < ISA_N(seq); i++)
				WriteMacInt32(longer + 4 * i, seq[i]);
			flush();
			for (int sticky = 0; sticky < 2; sticky++) {
				// With the exception bit already set, FX is set only for a new XX
				const uint32 bit = (before0 & OE) ? OX : UX;
				const uint32 before = before0 | (sticky ? bit : 0);
				const uint32 want = sticky ? (after0 & ~FX) | ((after0 & XX) ? FX : 0) : after0;
				const uint32 want_cr = rc ? (want >> 28) << 24 : 0;
				uint64 ref_f0 = 0, ref_f8 = 0;
				uint32 ref_cr = 0;
				for (int l = 0; l < LEG_COUNT; l++) {
					if (!legs[l])
						continue;
					n++;
					const bool lone = l == LEG_INTERP || l == LEG_JIT;
					const uint32 routine = lone ? alone : longer, end = routine + (lone ? 8 : 4 * ISA_N(seq));
					select_jit(jit_avail && l >= LEG_JIT);
					for (int i = 0; i < 32; i++)
						cpu->fpr_dw(i) = 0x3ff0000000000000ULL + i;
					cpu->fpr_dw(0) = 0x3ff0000000000000ULL;
					cpu->fpr_dw(1) = fa;
					cpu->fpr_dw(2) = fb;
					cpu->fpr_dw(3) = fc;
					cpu->gpr(3) = 0;
					cpu->cr().set(0);
					cpu->fpscr_sync();	// no record left from before
					cpu->fpscr() = before;
					fesetround(isa_fe_modes[before & 3]);
					feclearexcept(FE_ALL_EXCEPT);
					cpu->execute(routine);
					const uint64 f0 = cpu->fpr_dw(0), f8 = cpu->fpr_dw(8);
					const uint32 cr = cpu->cr().get(), after = cpu->fpscr();
					bool ok = cpu->pc() == end && f0 == result && after == want && (uint32)f8 == after && cr == want_cr;
					if (l == LEG_INTERP) {
						ref_f0 = f0; ref_f8 = f8; ref_cr = cr;
					} else if (legs[LEG_INTERP])
						ok = ok && f0 == ref_f0 && f8 == ref_f8 && cr == ref_cr;
					if (ok)
						continue;
					if (failed++ < 8)
						fprintf(stderr, "ISA-TEST: FAIL fp-adjusted %s, %s%s%s with fpscr %08x: f0 %08x%08x (want %08x%08x), "
								"fpscr %08x (want %08x), mffs %08x%08x, cr %08x (want %08x), pc %08x (want %08x)\n",
								isa_leg_names[l], name, how, rc ? ", Rc" : "", before,
								(uint32)(f0 >> 32), (uint32)f0, (uint32)(result >> 32), (uint32)result,
								after, want, (uint32)(f8 >> 32), (uint32)f8, cr, want_cr, cpu->pc(), end);
				}
			}
		}
	};
	for (int r = 0; r < ISA_N(rows); r++)
		run(rows[r].op, rows[r].before, rows[r].a, rows[r].b, rows[r].c, rows[r].result, rows[r].after, rows[r].name, "");
	for (int r = 0; r < ISA_N(zero_rows); r++)
		for (int z = 0; z < 2; z++)
			for (int rn = 0; rn < 4; rn++)
				run(zero_rows[r].op, zero_rows[r].enable | rn, zero_rows[r].a, z ? 0x8000000000000000ULL : 0, zero_rows[r].c,
					zero_rows[r].result[rn], zero_rows[r].after[rn], zero_rows[r].name, z ? ", frB -0" : ", frB +0");
	fesetround(isa_fe_modes[0]);
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: fp-adjusted: %d cases, %d fail\n", n, failed);
	return failed;
}

// fp-fprf: an arithmetic instruction whose result is a normal number or a
// zero of either sign, then an instruction that keeps FPRF, changes part
// of it or sets it again, then mffs, on every leg. Compiled FP arithmetic
// may leave FPRF to be worked out later, from a copy of its result; this
// checks that every instruction that depends on FPRF or writes it finds it
// up to date. FPRF must be what the 32-bit PowerPC Programming
// Environments Manual says (Table 3-10: the class and sign of the result;
// 3.3.6.1: an enabled invalid operation or zero divide leaves it; a
// compare sets FPCC, four of its five bits, and leaves C; a move to FPSCR
// field 3 writes C alone; fmr and mcrfs leave it), and for
// fctiwz, where the manual leaves it undefined, what the interpreter
// keeps. Each leg must also leave what the interpreter's leg leaves, bit
// for bit. Returns the cases that fail.
int isa_tester::check_fp_fprf(const bool *legs, uint32 code, uint32 win)
{
	const uint32 FPRF = 0x0001f000, C = 0x00010000, VE = 0x80, ZE = 0x10;
	static const uint64 in[] = {
		0x3ff0000000000000ULL,	// f0 1 (the second's frD before)
		0x3fd5555555555555ULL,	// f1 1/3
		0x4008000000000000ULL,	// f2 3
		0x0000000000000000ULL,	// f3 +0
		0x7ff0000000000001ULL,	// f4 signalling NaN
		0x7ff8000000000000ULL,	// f5 quiet NaN
		0x3ff0000000000000ULL,	// f6 1
		0x4000000000000000ULL,	// f7 2 (the first's frD before)
		0x0000000000000000ULL,	// f8 (mffs)
		0xc008000000000000ULL,	// f9 -3
		0x8000000000000000ULL,	// f10 -0
		0x0000000000000000ULL,	// f11 0 (for mtfsf)
	};
	#define ISA_FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
	static const struct {
		uint32 op;		// into f7
		uint32 fprf;	// of its result
		const char *name;
	} firsts[] = {
		{ ISA_FA(63, 21, 7, 1, 2, 0), 0x04000, "fadd +" },
		{ ISA_FA(63, 21, 7, 1, 9, 0), 0x08000, "fadd -" },
		{ ISA_FA(63, 20, 7, 2, 2, 0), 0x02000, "fsub +0" },
		{ ISA_FA(63, 25, 7, 10, 0, 2), 0x12000, "fmul -0" },
		{ ISA_FA(59, 21, 7, 1, 2, 0), 0x04000, "fadds +" },
		{ ISA_FA(63, 31, 7, 3, 3, 2), 0x12000, "fnmadd -0" },
		{ ISA_FA(59, 25, 7, 9, 0, 2), 0x08000, "fmuls -" },
		{ ISA_FA(63, 18, 7, 3, 9, 0), 0x12000, "fdiv -0" },
	};
	enum { KEEP, FPCC, CLEAR_C, SET, SET_UNLESS_VE, SET_UNLESS_ZE };
	static const struct {
		uint32 op;
		int rule;
		uint32 fprf;	// FPCC: the four bits; SET*: all five
		const char *name;
	} seconds[] = {
		{ ISA_OR(3), KEEP, 0, "nothing" },
		{ (63u << 26) | (1 << 23) | (1 << 16) | (2 << 11), FPCC, 0x8000, "fcmpu, less" },
		{ (63u << 26) | (1 << 23) | (1 << 16) | (5 << 11), FPCC, 0x1000, "fcmpu, unordered" },
		{ (63u << 26) | (1 << 23) | (2 << 16) | (1 << 11) | (32 << 1), FPCC, 0x4000, "fcmpo, greater" },
		{ ISA_FA(63, 15, 0, 0, 5, 0), KEEP, 0, "fctiwz of a quiet NaN" },
		{ ISA_FA(63, 15, 0, 0, 2, 0), KEEP, 0, "fctiwz of 3" },
		{ ISA_FA(63, 14, 0, 0, 1, 0), KEEP, 0, "fctiw of 1/3" },
		{ ISA_FA(63, 12, 0, 0, 4, 0), SET_UNLESS_VE, 0x11000, "frsp of a signalling NaN" },
		{ ISA_FA(63, 12, 0, 0, 9, 0), SET, 0x08000, "frsp of -3" },
		{ ISA_FA(63, 21, 0, 1, 4, 0), SET_UNLESS_VE, 0x11000, "fadd of a signalling NaN" },
		{ ISA_FA(63, 18, 0, 6, 3, 0), SET_UNLESS_ZE, 0x05000, "fdiv by 0" },
		{ ISA_FA(63, 25, 0, 2, 0, 9), SET, 0x08000, "fmul, 3 by -3" },
		{ ISA_FA(63, 20, 0, 6, 6, 0), SET, 0x02000, "fsub, 1 from 1" },
		{ (63u << 26) | (0x80 << 17) | (11 << 11) | (711 << 1), KEEP, 0, "mtfsf 0x80" },
		{ (63u << 26) | (0x10 << 17) | (11 << 11) | (711 << 1), CLEAR_C, 0, "mtfsf 0x10" },
		{ (63u << 26) | (7 << 23) | (0 << 12) | (134 << 1), KEEP, 0, "mtfsfi 7,0" },
		{ (63u << 26) | (3 << 23) | (0 << 12) | (134 << 1), CLEAR_C, 0, "mtfsfi 3,0" },
		{ (63u << 26) | (30 << 21) | (70 << 1), KEEP, 0, "mtfsb0 30" },
		{ (63u << 26) | (5 << 21) | (38 << 1), KEEP, 0, "mtfsb1 5" },
		{ (63u << 26) | (2 << 23) | (4 << 18) | (64 << 1), KEEP, 0, "mcrfs cr2,4" },
		{ (63u << 26) | (2 << 23) | (3 << 18) | (64 << 1), KEEP, 0, "mcrfs cr2,3" },
		{ (63u << 26) | (7 << 21) | (6 << 11) | (72 << 1), KEEP, 0, "fmr over the result" },
		{ (63u << 26) | (7 << 21) | (7 << 11) | (40 << 1), KEEP, 0, "fneg of the result" },
	};
	#undef ISA_FA
	const uint32 fpscrs[] = { 0, VE | ZE };
	const uint32 mffs = (63u << 26) | (8 << 21) | (583 << 1);	// mffs f8
	int failed = 0, n = 0;
	for (int p = 0; p < ISA_N(firsts); p++)
		for (int q = 0; q < ISA_N(seconds); q++) {
			const uint32 alone = code, longer = code + ISA_LONG;
			for (uint32 a = 0; a < ISA_SLOT; a += 4)
				WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
			// Alone, with mfcr between the two: compiled code that leaves out
			// a record that the next operation overwrites keeps it here
			WriteMacInt32(alone, firsts[p].op);
			WriteMacInt32(alone + 4, (31u << 26) | (5 << 21) | (19 << 1));	// mfcr r5
			WriteMacInt32(alone + 8, seconds[q].op);
			WriteMacInt32(alone + 12, mffs);
			// In the block, one more operation first (its record is never
			// read), and between the two an integer instruction, an FP move
			// and an FP store, which leave the FPSCR alone
			const uint32 pre = (63u << 26) | (13 << 21) | (9 << 16) | (9 << 6) | (25 << 1);	// fmul f13,f9,f9
			const uint32 stfd = (54u << 26) | (2 << 21) | (4 << 16);	// stfd f2,0(r4)
			const uint32 seq[] = { ISA_OR(3), ISA_FMR(1), pre, firsts[p].op, ISA_OR(3), ISA_FMR(12), stfd,
				seconds[q].op, mffs, ISA_CROR(2), ISA_CROR(26) };
			for (int i = 0; i < ISA_N(seq); i++)
				WriteMacInt32(longer + 4 * i, seq[i]);
			flush();
			for (int f = 0; f < ISA_N(fpscrs); f++) {
				uint64 ref_f0 = 0, ref_f7 = 0, ref_f8 = 0;
				uint32 ref_cr = 0, ref_after = 0;
				for (int l = 0; l < LEG_COUNT; l++) {
					if (!legs[l])
						continue;
					n++;
					const bool lone = l == LEG_INTERP || l == LEG_JIT;
					const uint32 routine = lone ? alone : longer, end = routine + (lone ? 16 : 4 * ISA_N(seq));
					select_jit(jit_avail && l >= LEG_JIT);
					for (int i = 0; i < 32; i++)
						cpu->fpr_dw(i) = i < ISA_N(in) ? in[i] : 0x3ff0000000000000ULL + i;
					cpu->gpr(3) = 0;
					cpu->gpr(4) = win + 0x40;
					cpu->cr().set(0);
					// FPRF starts as something no case here ends with
					cpu->fpscr() = fpscrs[f] | 0x0001f000;
					fesetround(isa_fe_modes[0]);
					feclearexcept(FE_ALL_EXCEPT);
					cpu->execute(routine);
					const uint64 f0 = cpu->fpr_dw(0), f7 = cpu->fpr_dw(7), f8 = cpu->fpr_dw(8);
					const uint32 cr = cpu->cr().get(), after = cpu->fpscr();
					uint32 want = firsts[p].fprf;
					switch (seconds[q].rule) {
					case FPCC:			want = (want & C) | seconds[q].fprf; break;
					case CLEAR_C:		want &= ~C; break;
					case SET:			want = seconds[q].fprf; break;
					case SET_UNLESS_VE:	if (!(fpscrs[f] & VE)) want = seconds[q].fprf; break;
					case SET_UNLESS_ZE:	if (!(fpscrs[f] & ZE)) want = seconds[q].fprf; break;
					}
					bool ok = cpu->pc() == end && (after & FPRF) == want && (uint32)f8 == after;
					// And the interpreter's leg, bit for bit
					if (l == LEG_INTERP) {
						ref_f0 = f0; ref_f7 = f7; ref_f8 = f8; ref_cr = cr; ref_after = after;
					} else if (legs[LEG_INTERP])
						ok = ok && f0 == ref_f0 && f7 == ref_f7 && f8 == ref_f8 && cr == ref_cr && after == ref_after;
					if (ok)
						continue;
					if (failed++ < 8)
						fprintf(stderr, "ISA-TEST: FAIL fp-fprf %s, %s then %s with fpscr %08x: fpscr %08x (want FPRF %05x), "
								"mffs %08x%08x, f7 %08x%08x, f0 %08x%08x, cr %08x, pc %08x (want %08x)\n",
								isa_leg_names[l], firsts[p].name, seconds[q].name, fpscrs[f], after, want,
								(uint32)(f8 >> 32), (uint32)f8, (uint32)(f7 >> 32), (uint32)f7,
								(uint32)(f0 >> 32), (uint32)f0, cr, cpu->pc(), end);
				}
			}
		}
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: fp-fprf: %d cases, %d fail\n", n, failed);
	return failed;
}

// fpscr-moves: mtfsfi, mtfsf, mtfsb0, mtfsb1 and mcrfs on a set FPSCR,
// then mffs, on every leg, against the FPSCR and CR worked out by hand
// from the 32-bit PowerPC Programming Environments Manual (section 8.2,
// each instruction; 2.1.4, the FPSCR): mtfsfi places IMM in field crfD,
// mtfsf frB's low word in the fields FM names; FX changes only when field
// 0 is written, and then takes the written bit, not the usual rule; FEX
// and VX cannot be written and follow the other bits; mtfsb1 sets FX when
// an exception bit goes from 0 to 1; mcrfs copies a field into the CR and
// clears the exception bits it copied; a record form copies FX, FEX, VX
// and OX into CR1. Each leg must also leave what the interpreter's leg
// leaves. Returns the cases that fail.
int isa_tester::check_fpscr_moves(const bool *legs, uint32 code)
{
	#define ISA_FSFI(d, imm, rc) ((63u << 26) | ((d) << 23) | ((imm) << 12) | (134 << 1) | (rc))
	#define ISA_FSF(fm, rc) ((63u << 26) | ((fm) << 17) | (11 << 11) | (711 << 1) | (rc))
	#define ISA_FSB(set, b, rc) ((63u << 26) | ((b) << 21) | ((set) ? 38 << 1 : 70 << 1) | (rc))
	#define ISA_MCRFS(d, s) ((63u << 26) | ((d) << 23) | ((s) << 18) | (64 << 1))
	static const struct {
		uint32 op;
		uint32 before;	// the FPSCR
		uint32 frb;		// f11's low word, for mtfsf
		uint32 after;	// the FPSCR
		uint32 cr;		// from 0
		const char *name;
	} moves[] = {
		{ ISA_FSFI(0, 15, 1), 0x27a91702, 0, 0xb7a91702, 0x0b000000, "mtfsfi. 0,15: FX and OX from IMM, FEX and VX follow" },
		{ ISA_FSFI(0, 0, 0), 0xb7a91702, 0, 0x27a91702, 0, "mtfsfi 0,0: FX and OX cleared, VX follows" },
		{ ISA_FSFI(1, 8, 0), 0x00000000, 0, 0x08000000, 0, "mtfsfi 1,8: UX, FX left" },
		{ ISA_FSFI(1, 1, 0), 0x00000080, 0, 0x61000080, 0, "mtfsfi 1,1: VXSNAN with VE, VX and FEX follow" },
		{ ISA_FSFI(2, 8, 1), 0x00000000, 0, 0x20800000, 0x02000000, "mtfsfi. 2,8: VXISI" },
		{ ISA_FSFI(3, 6, 0), 0x00010000, 0, 0x00060000, 0, "mtfsfi 3,6: FR and FI, C cleared" },
		{ ISA_FSFI(4, 10, 0), 0x0001f000, 0, 0x0001a000, 0, "mtfsfi 4,10: FPCC, C left" },
		{ ISA_FSFI(5, 7, 0), 0x00000000, 0, 0x20000700, 0, "mtfsfi 5,7: VXSOFT, VXSQRT, VXCVI" },
		{ ISA_FSFI(6, 9, 0), 0x04000000, 0, 0x44000090, 0, "mtfsfi 6,9: VE and ZE, FEX follows ZX" },
		{ ISA_FSFI(7, 1, 0), 0x00000000, 0, 0x00000001, 0, "mtfsfi 7,1: RN" },
		{ ISA_FSF(0x80, 0), 0x00000000, 0x90000000, 0x90000000, 0, "mtfsf 0x80: FX and OX from frB" },
		{ ISA_FSF(0x40, 0), 0x00000000, 0x08000000, 0x08000000, 0, "mtfsf 0x40: UX, FX left" },
		{ ISA_FSF(0xc0, 1), 0x00000000, 0x6f000000, 0x2f000000, 0x02000000, "mtfsf. 0xc0: FEX and VX not from frB" },
		{ ISA_FSF(0x09, 0), 0x00000000, 0xffffa00b, 0x0000a00b, 0, "mtfsf 0x09: fields 4 and 7 only" },
		{ ISA_FSB(1, 3, 0), 0x00000000, 0, 0x90000000, 0, "mtfsb1 3: OX, and FX" },
		{ ISA_FSB(1, 3, 0), 0x10000000, 0, 0x10000000, 0, "mtfsb1 3 when set: FX left" },
		{ ISA_FSB(1, 1, 0), 0x00000000, 0, 0x00000000, 0, "mtfsb1 1: FEX cannot be set" },
		{ ISA_FSB(1, 24, 0), 0x21000000, 0, 0x61000080, 0, "mtfsb1 24: VE, FEX follows" },
		{ ISA_FSB(0, 0, 0), 0x90000000, 0, 0x10000000, 0, "mtfsb0 0: FX" },
		{ ISA_FSB(0, 3, 1), 0x90000000, 0, 0x80000000, 0x08000000, "mtfsb0. 3: OX" },
		{ ISA_MCRFS(2, 0), 0xb7a91702, 0, 0x27a91702, 0x00b00000, "mcrfs cr2,0: FX and OX cleared" },
		{ ISA_MCRFS(3, 1), 0x2f000000, 0, 0x00000000, 0x000f0000, "mcrfs cr3,1: field 1 cleared, VX follows" },
		{ ISA_MCRFS(4, 3), 0x200f0000, 0, 0x00070000, 0x0000f000, "mcrfs cr4,3: VXVC cleared, FR, FI and C left" },
		{ ISA_MCRFS(1, 4), 0x0000a000, 0, 0x0000a000, 0x0a000000, "mcrfs cr1,4: FPCC left" },
		{ ISA_MCRFS(5, 5), 0x20000700, 0, 0x00000000, 0x00000700, "mcrfs cr5,5: field 5 cleared" },
		{ ISA_MCRFS(0, 6), 0x44000090, 0, 0x44000090, 0x90000000, "mcrfs cr0,6: enables left" },
	};
	#undef ISA_FSFI
	#undef ISA_FSF
	#undef ISA_FSB
	#undef ISA_MCRFS
	const uint32 mffs = (63u << 26) | (8 << 21) | (583 << 1);	// mffs f8
	int failed = 0, n = 0;
	for (int p = 0; p < ISA_N(moves); p++) {
		const uint32 alone = code, longer = code + ISA_LONG;
		for (uint32 a = 0; a < ISA_SLOT; a += 4)
			WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
		WriteMacInt32(alone, moves[p].op);
		WriteMacInt32(alone + 4, mffs);
		const uint32 seq[] = { ISA_OR(3), ISA_FMR(1), moves[p].op, mffs, ISA_CROR(2), ISA_CROR(26) };
		for (int i = 0; i < ISA_N(seq); i++)
			WriteMacInt32(longer + 4 * i, seq[i]);
		flush();
		uint64 ref_f8 = 0;
		uint32 ref_cr = 0;
		for (int l = 0; l < LEG_COUNT; l++) {
			if (!legs[l])
				continue;
			n++;
			const bool lone = l == LEG_INTERP || l == LEG_JIT;
			const uint32 routine = lone ? alone : longer, end = routine + (lone ? 8 : 4 * ISA_N(seq));
			select_jit(jit_avail && l >= LEG_JIT);
			for (int i = 0; i < 32; i++)
				cpu->fpr_dw(i) = 0x3ff0000000000000ULL + i;
			cpu->fpr_dw(11) = 0xfff8000000000000ULL | moves[p].frb;
			cpu->gpr(3) = 0;
			cpu->cr().set(0);
			cpu->fpscr_sync();	// no record left from before
			cpu->fpscr() = moves[p].before;
			fesetround(isa_fe_modes[0]);
			feclearexcept(FE_ALL_EXCEPT);
			cpu->execute(routine);
			const uint64 f8 = cpu->fpr_dw(8);
			const uint32 cr = cpu->cr().get(), after = cpu->fpscr();
			bool ok = cpu->pc() == end && after == moves[p].after && cr == moves[p].cr && (uint32)f8 == after;
			if (l == LEG_INTERP) {
				ref_f8 = f8; ref_cr = cr;
			} else if (legs[LEG_INTERP])
				ok = ok && f8 == ref_f8 && cr == ref_cr;
			if (ok)
				continue;
			if (failed++ < 8)
				fprintf(stderr, "ISA-TEST: FAIL fpscr-moves %s, %s, from fpscr %08x: fpscr %08x (want %08x), cr %08x (want %08x), "
						"mffs %08x%08x, pc %08x (want %08x)\n",
						isa_leg_names[l], moves[p].name, moves[p].before, after, moves[p].after, cr, moves[p].cr,
						(uint32)(f8 >> 32), (uint32)f8, cpu->pc(), end);
		}
	}
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	cpu->fpscr() = 0;
	fesetround(isa_fe_modes[0]);
	fprintf(stderr, "ISA-TEST: fpscr-moves: %d cases, %d fail\n", n, failed);
	return failed;
}

// fp-chains: 40000 runs of up to twelve instructions drawn by a fixed generator,
// mostly FP arithmetic of every kind on operands of every class (results
// feed later operands), among instructions that leave the FPSCR alone (or,
// fmr, fneg, stfd, lfd) and ones that read it, change part of it or set
// the enables and the rounding mode (fcmpu, fctiwz, frsp, mffs, mcrfs,
// mtfsfi, mtfsb0 and mtfsb1, a record form, mfcr); mffs ends each. Each
// run starts with enables and a rounding mode drawn too. Compiled code
// works the FPSCR out late and leaves out what a later operation
// overwrites; this checks that it is all there whenever something looks.
// Then 20000 runs whose results are mostly zeros, of both signs: x - x,
// sums and differences of +0 and -0, products and quotients with a zero
// operand, x over an infinity, products and quotients of tiny numbers
// that come to zero, the multiply-adds with a zero product or that cancel
// (1 * x - x; x * 1 + -x), each in its double and single form; frsp of
// zeros; mtfsfi changing the rounding mode between them; readers (mffs,
// mcrfs of FPRF and of FR and FI, fcmpu against a zero, a record form).
// f0 is +0, f1 -0, f2 and f3 the infinities and f4 1.0; each run starts
// in one of the four rounding modes, now and then with enables (OE and UE
// among them) or with FR, FI and FPRF already set. The compiled run must
// leave every FPR, the FPSCR and the CR as the interpreter's run leaves
// them, bit for bit; nothing here says which is right. Then 20000 runs of
// 4 to 24 instructions made to leave FP records unread: operations that
// write one (the arithmetic, frsp, fctiwz), with between them operations
// that leave a record pending (fmr, fneg, fabs, fnabs, fsel, fcmpu, or,
// addi, mfcr, stfd, lfd, lfs) and ones that read or change the FPSCR or
// leave the block (mffs, mcrfs, mtfsfi, mtfsb0 and mtfsb1, a record form,
// isync, fctiw, fres, vaddfp, which tests the rounding mode, stswx, which
// the JIT leaves to the interpreter, and forward bc and b, which end the
// block); a record that compiled code leaves out on the promise of a later
// one is missed where any of these comes first. Returns the cases that
// fail (none without a JIT).
int isa_tester::check_fp_chains(const bool *legs, uint32 code, uint32 win)
{
	static const uint64 pool[] = {
		0x0000000000000000ULL, 0x8000000000000000ULL, 0x3ff0000000000000ULL, 0xbff0000000000000ULL,
		0x3fd5555555555555ULL, 0x4008000000000000ULL, 0xc008000000000000ULL, 0x3ff0000000000001ULL,
		0x0010000000000000ULL, 0x0008000000000000ULL, 0x0000000000000001ULL, 0x7fefffffffffffffULL,
		0x7fe0000000000000ULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff8000000000000ULL,
		0x7ff0000000000001ULL, 0xfff8000000001234ULL, 0x3810000000000000ULL, 0x3800000000000000ULL,
		0x36a0000000000000ULL, 0x3690000000000000ULL, 0x47efffffe0000000ULL, 0x47e0000000000000ULL,
		0x47f0000000000000ULL, 0x3ff0000010000000ULL, 0x3ff0000020000000ULL, 0x3fefffffe0000000ULL,
		0x4170000000000000ULL, 0x3fb999999999999aULL, 0x3bc79ca10c924223ULL, 0x46293e5939a08ceaULL,
		0xc170000010000000ULL, 0x3ff8000000000000ULL, 0x4000000000000000ULL, 0x3fe0000000000000ULL,
		0xbfd5555560000000ULL, 0x400921fb54442d18ULL, 0x3810000010000000ULL, 0xb80fffffe0000000ULL,
	};
	static const uint32 fpscrs[] = { 0, 0, 0, 0, 0, 1, 2, 3, 0x80, 0x10, 0x90, 0xf8, 0x93, 0x81 };
	// The zeros' set: f5 to f11 from these (small numbers whose products
	// and quotients come to zero, a huge one to divide by, zeros again)
	static const uint64 zpool[] = {
		0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x4008000000000000ULL, 0xbfb999999999999aULL,
		0x400921fb54442d18ULL, 0x2000000000000000ULL, 0xa000000000000000ULL, 0x1000000000000000ULL,
		0x0170000000000000ULL, 0x0010000000000000ULL, 0x0000000000000001ULL, 0x8000000000000001ULL,
		0x3690000000000000ULL, 0x3b40000000000000ULL, 0x7fe0000000000000ULL, 0x3ff0000000000001ULL,
		0x0000000000000000ULL, 0x8000000000000000ULL,
	};
	static const uint32 zfpscrs[] = {
		0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0x08, 0x0b, 0x80, 0x12, 0x40, 0x20, 0x63, 0xf9,
		0x0007f000, 0x02061003, 0x82000002, 0x00020001,
	};
	if (!legs[LEG_INTERP] || !jit_avail || !(legs[LEG_JIT] || legs[LEG_JIT_BLOCK])) {
		fprintf(stderr, "ISA-TEST: fp-chains: no JIT leg; not run\n");
		return 0;
	}
	enum { CASES = 40000, ZERO_CASES = 20000, DEAD_CASES = 20000, MAX_LEN = 12, DEAD_LEN = 24, FPRS = 12 };
	// The dead records' set draws from a generator of its own, so that the
	// first two sets stay as they were
	uint32 rng = 0x2545f491, rng_dead = 0x6c8e9cf5;
	#define ISA_RND() (*rp ^= *rp << 13, *rp ^= *rp >> 17, *rp ^= *rp << 5, *rp)
	#define ISA_FA(o, x, d, a, b, c) (((uint32)(o) << 26) | ((d) << 21) | ((a) << 16) | ((b) << 11) | ((c) << 6) | ((x) << 1))
	int failed = 0, failed_zero = 0, failed_dead = 0;
	for (int n = 0; n < CASES + ZERO_CASES + DEAD_CASES; n++) {
		uint32 seq[DEAD_LEN + 1];
		const bool zero = n >= CASES && n < CASES + ZERO_CASES, dead = n >= CASES + ZERO_CASES;
		uint32 *const rp = dead ? &rng_dead : &rng;
		int len = zero || dead ? 0 : 2 + ISA_RND() % (MAX_LEN - 1);
		const int zlen = zero ? 2 + ISA_RND() % (MAX_LEN - 2) : 0;
		while (len < zlen) {
			// frD from f5 to f11; x and y from f4 to f11; z +0 or -0
			const uint32 r = ISA_RND();
			const uint32 po = r >> 31 ? 59u : 63u, d = 5 + (r >> 4) % 7, x = 4 + (r >> 8) % 8, y = 4 + (r >> 12) % 8;
			const uint32 z = (r >> 16) & 1, z2 = (r >> 17) & 1;
			static const uint32 madd[] = { 29, 28, 31, 30 };	// fmadd fmsub fnmadd fnmsub
			const uint32 m = madd[(r >> 18) & 3];
			switch (r % 32) {
			case 0: case 1: case 2: seq[len++] = ISA_FA(po, 20, d, x, x, 0); break;		// fsub x - x
			case 3: case 4: seq[len++] = ISA_FA(po, 21, d, z, z2, 0); break;			// fadd +-0 + +-0
			case 5: seq[len++] = ISA_FA(po, 20, d, z, z2, 0); break;					// fsub +-0 - +-0
			case 6: seq[len++] = ISA_FA(po, 21, d, x, z, 0); break;						// fadd x + +-0
			case 7: case 8: seq[len++] = (r >> 20) & 1 ? ISA_FA(po, 25, d, z, 0, x) : ISA_FA(po, 25, d, x, 0, z); break;	// fmul by +-0
			case 9: case 10: seq[len++] = ISA_FA(po, 25, d, x, 0, y); break;			// fmul x * y
			case 11: seq[len++] = ISA_FA(po, 18, d, z, x, 0); break;					// fdiv +-0 / x
			case 12: seq[len++] = ISA_FA(po, 18, d, x, 2 + z, 0); break;				// fdiv x / +-infinity
			case 13: seq[len++] = ISA_FA(po, 18, d, x, y, 0); break;					// fdiv x / y
			case 14: case 15: case 16: seq[len++] = ISA_FA(po, m, d, z, z2, x); break;	// +-0 * x +- +-0
			case 17: case 18: seq[len++] = ISA_FA(po, m, d, x, y, z); break;			// x * +-0 +- y
			case 19: case 20: seq[len++] = ISA_FA(po, (r >> 20) & 1 ? 30u : 28u, d, 4, x, x); break;	// 1 * x - x, fmsub, fnmsub
			case 21: case 22:	// fneg y,x then x * 1 + y: fmadd, fnmadd
				if (len + 2 > MAX_LEN || y == 4)
					continue;
				seq[len++] = (63u << 26) | (y << 21) | (x << 11) | (40 << 1);
				seq[len++] = ISA_FA(po, (r >> 20) & 1 ? 31u : 29u, d, x, y, 4);
				break;
			case 23: seq[len++] = ISA_FA(po, m, d, x, y, x); break;						// x * x +- y
			case 24: case 25: seq[len++] = ISA_FA(63, 12, d, 0, (r >> 20) & 1 ? z : x, 0); break;	// frsp
			case 26:
				switch ((r >> 20) & 3) {
				case 0: seq[len++] = (63u << 26) | (d << 21) | (x << 11) | (40 << 1); break;	// fneg
				case 1: seq[len++] = (63u << 26) | (d << 21) | (z << 11) | (72 << 1); break;	// fmr from +-0
				case 2: seq[len++] = (63u << 26) | (d << 21) | (x << 11) | (264 << 1); break;	// fabs
				default: seq[len++] = (63u << 26) | (d << 21) | (x << 11) | (136 << 1); break;	// fnabs
				}
				break;
			case 27: seq[len++] = (63u << 26) | ((12 + (r >> 20) % 4) << 21) | (583 << 1); break;	// mffs f12 to f15
			case 28: seq[len++] = (63u << 26) | (((r >> 20) & 7) << 23) | ((3 + z) << 18) | (64 << 1); break;	// mcrfs crf,3 or 4
			case 29: seq[len++] = (63u << 26) | (((r >> 20) & 7) << 23) | (x << 16) | (z << 11); break;	// fcmpu crf,x,+-0
			case 30: seq[len++] = (63u << 26) | (7 << 23) | (((r >> 20) & 3) << 12) | (134 << 1); break;	// mtfsfi 7,RN
			default: seq[len++] = ISA_FA(po, (r >> 20) & 1 ? 20u : 21u, d, x, (r >> 21) & 1 ? x : z, 0) | 1; break;	// fsub. x - x, fadd. x + +-0
			}
		}
		const int dlen = dead ? 4 + ISA_RND() % (DEAD_LEN - 3) : 0;
		while (len < dlen) {
			const uint32 r = ISA_RND();
			const uint32 d = (r >> 8) % FPRS, a = (r >> 12) % FPRS, b = (r >> 16) % FPRS, c = (r >> 20) % FPRS;
			const uint32 pick = r % 100, sel = r >> 24;
			if (pick < 45) {	// writes a record
				static const uint32 xo[] = { 21, 20, 25, 18, 29, 28, 31, 30 };	// fadd fsub fmul fdiv fmadd fmsub fnmadd fnmsub
				const uint32 x = xo[sel % 8], po = (sel >> 3) & 1 ? 59 : 63;
				if (pick < 37)
					seq[len++] = x == 25 ? ISA_FA(po, x, d, a, 0, c) : x >= 28 ? ISA_FA(po, x, d, a, b, c) : ISA_FA(po, x, d, a, b, 0);
				else
					seq[len++] = ISA_FA(63, pick < 41 ? 12u : 15u, d, 0, b, 0);	// frsp, fctiwz
			}
			else if (pick < 72) {	// leaves it pending
				switch (sel % 12) {
				case 0: seq[len++] = (63u << 26) | (d << 21) | (b << 11) | (72 << 1); break;		// fmr
				case 1: seq[len++] = (63u << 26) | (d << 21) | (b << 11) | (40 << 1); break;		// fneg
				case 2: seq[len++] = (63u << 26) | (d << 21) | (b << 11) | (264 << 1); break;		// fabs
				case 3: seq[len++] = (63u << 26) | (d << 21) | (b << 11) | (136 << 1); break;		// fnabs
				case 4: seq[len++] = ISA_FA(63, 23, d, a, b, c); break;								// fsel
				case 5: seq[len++] = (63u << 26) | ((sel >> 4 & 7) << 23) | (a << 16) | (b << 11); break;	// fcmpu
				case 6: seq[len++] = ISA_OR(3); break;
				case 7: seq[len++] = (14u << 26) | (5 << 21) | (5 << 16) | 1; break;				// addi r5,r5,1
				case 8: seq[len++] = (31u << 26) | (5 << 21) | (19 << 1); break;					// mfcr r5
				case 9: seq[len++] = (54u << 26) | (a << 21) | (4 << 16); break;					// stfd fA,0(r4)
				case 10: seq[len++] = (50u << 26) | (d << 21) | (4 << 16) | 8; break;				// lfd fD,8(r4)
				default: seq[len++] = (48u << 26) | (d << 21) | (4 << 16) | 8; break;				// lfs fD,8(r4)
				}
			}
			else if (pick < 90) {	// reads or changes the FPSCR, or leaves the block
				switch (sel % 12) {
				case 0: case 1: case 11: seq[len++] = (63u << 26) | ((12 + (sel >> 4) % 4) << 21) | (583 << 1); break;	// mffs f12 to f15
				case 2: seq[len++] = (63u << 26) | ((sel >> 4 & 7) << 23) | (((sel >> 2) % 8) << 18) | (64 << 1); break;	// mcrfs
				case 3: seq[len++] = (63u << 26) | (7 << 23) | (((sel >> 4) & 3) << 12) | (134 << 1); break;	// mtfsfi 7,RN
				case 4: seq[len++] = (63u << 26) | ((24 + ((sel >> 4) & 3)) << 21) | ((sel >> 6 & 1 ? 38 : 70) << 1); break;	// mtfsb1, mtfsb0 24 to 27
				case 5: seq[len++] = (sel >> 5) & 1 ? ISA_FA((sel >> 4) & 1 ? 59 : 63, 21, d, a, b, 0) | 1 : ISA_FA((sel >> 4) & 1 ? 59 : 63, 25, d, a, 0, c) | 1; break;	// fadd., fmul.
				case 6: seq[len++] = 0x4c00012c; break;												// isync
				case 7: seq[len++] = ISA_FA(63, 14, d, 0, b, 0); break;								// fctiw
				case 8: seq[len++] = ISA_FA(59, 24, d, 0, b, 0); break;								// fres
				case 9: seq[len++] = (4u << 26) | (1 << 21) | (2 << 16) | (3 << 11) | 10; break;		// vaddfp v1,v2,v3
				default: seq[len++] = (31u << 26) | (5 << 21) | (0 << 16) | (4 << 11) | (661 << 1); break;	// stswx r5,0,r4 (XER says 0 bytes)
				}
			}
			else {	// bc on a CR bit, or b, past 1 to 3 instructions, at most to the mffs at the end
				const uint32 r2 = ISA_RND();
				const int to = len + 2 + (int)(r2 % 3) > dlen ? dlen : len + 2 + (int)(r2 % 3);
				const uint32 disp = 4 * (uint32)(to - len);
				seq[len++] = (r2 >> 8) % 8 == 0 ? (18u << 26) | disp : (16u << 26) | (((r2 >> 11) & 1 ? 12u : 4u) << 21) | (((r2 >> 12) & 31) << 16) | disp;
			}
		}
		for (int i = 0; i < len && !zero && !dead; i++) {
			const uint32 r = ISA_RND();
			const uint32 d = (r >> 8) % FPRS, a = (r >> 12) % FPRS, b = (r >> 16) % FPRS, c = (r >> 20) % FPRS;
			const uint32 pick = r % 100;
			if (pick < 62) {
				static const uint32 xo[] = { 21, 20, 25, 18, 29, 28, 31, 30 };	// fadd fsub fmul fdiv fmadd fmsub fnmadd fnmsub
				const uint32 x = xo[(r >> 24) % 8], po = (r >> 27) & 1 ? 59 : 63;
				seq[i] = x == 25 ? ISA_FA(po, x, d, a, 0, c) : x >= 28 ? ISA_FA(po, x, d, a, b, c) : ISA_FA(po, x, d, a, b, 0);
				if (pick == 0)
					seq[i] |= 1;	// The record form
			}
			else if (pick < 80) {
				switch ((r >> 24) % 5) {
				case 0: seq[i] = ISA_OR(3); break;
				case 1: seq[i] = (63u << 26) | (d << 21) | (b << 11) | (72 << 1); break;	// fmr
				case 2: seq[i] = (63u << 26) | (d << 21) | (b << 11) | (40 << 1); break;	// fneg
				case 3: seq[i] = (54u << 26) | (a << 21) | (4 << 16); break;				// stfd fA,0(r4)
				default: seq[i] = (50u << 26) | (d << 21) | (4 << 16) | 8; break;			// lfd fD,8(r4)
				}
			}
			else {
				switch ((r >> 24) % 11) {
				case 0: seq[i] = (63u << 26) | ((r >> 28 & 7) << 23) | (a << 16) | (b << 11); break;	// fcmpu
				case 1: seq[i] = ISA_FA(63, 15, d, 0, b, 0); break;							// fctiwz
				case 2: seq[i] = ISA_FA(63, 12, d, 0, b, 0); break;							// frsp
				case 3: seq[i] = (63u << 26) | ((12 + (r >> 28) % 4) << 21) | (583 << 1); break;	// mffs f12 to f15
				case 4: seq[i] = (63u << 26) | ((r >> 28 & 7) << 23) | (((r >> 20) % 8) << 18) | (64 << 1); break;	// mcrfs
				case 5: seq[i] = (63u << 26) | (7 << 23) | (((r >> 20) & 3) << 12) | (134 << 1); break;	// mtfsfi 7,RN
				case 6: seq[i] = (63u << 26) | (6 << 23) | (((r >> 20) & 9) << 12) | (134 << 1); break;	// mtfsfi 6: VE, ZE
				case 7: seq[i] = (63u << 26) | ((24 + ((r >> 20) & 3)) << 21) | (38 << 1); break;		// mtfsb1 24 to 27
				case 8: seq[i] = (63u << 26) | ((24 + ((r >> 20) & 3)) << 21) | (70 << 1); break;		// mtfsb0 24 to 27
				case 9: seq[i] = (31u << 26) | (5 << 21) | (19 << 1); break;				// mfcr r5
				default: seq[i] = ISA_FA(63, 14, d, 0, b, 0); break;						// fctiw
				}
			}
		}
		seq[len] = (63u << 26) | (31 << 21) | (583 << 1);	// mffs f31
		for (uint32 a = 0; a < ISA_SLOT; a += 4)
			WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
		for (int i = 0; i <= len; i++)
			WriteMacInt32(code + 4 * i, seq[i]);
		flush();
		uint64 in[FPRS];
		for (int i = 0; i < FPRS; i++)
			in[i] = zero ? zpool[ISA_RND() % ISA_N(zpool)] : pool[ISA_RND() % ISA_N(pool)];
		if (zero) {
			in[0] = 0; in[1] = 0x8000000000000000ULL; in[2] = 0x7ff0000000000000ULL; in[3] = 0xfff0000000000000ULL;
			in[4] = 0x3ff0000000000000ULL;
		}
		const uint32 fpscr = zero ? zfpscrs[ISA_RND() % ISA_N(zfpscrs)] : fpscrs[ISA_RND() % ISA_N(fpscrs)];
		uint64 ref[32];
		uint32 ref_fpscr = 0, ref_cr = 0, ref_pc = 0;
		for (int l = 0; l < 2; l++) {
			select_jit(l == 1);
			for (int i = 0; i < 32; i++)
				cpu->fpr_dw(i) = i < FPRS ? in[i] : 0x3ff0000000000000ULL + i;
			if (dead)
				cpu->xer().set(0);
			cpu->gpr(3) = 0;
			cpu->gpr(4) = win + 0x40;
			cpu->gpr(5) = 0;
			WriteMacInt32(win + 0x40, 0); WriteMacInt32(win + 0x44, 0);
			WriteMacInt32(win + 0x48, 0x40140000); WriteMacInt32(win + 0x4c, 0);	// 5.0
			cpu->cr().set(0);
			cpu->fpscr() = fpscr;
			fesetround(isa_fe_modes[fpscr & 3]);
			feclearexcept(FE_ALL_EXCEPT);
			cpu->execute(code);
			if (l == 0) {
				for (int i = 0; i < 32; i++)
					ref[i] = cpu->fpr_dw(i);
				ref_fpscr = cpu->fpscr(); ref_cr = cpu->cr().get(); ref_pc = cpu->pc();
				continue;
			}
			int bad = -1;
			for (int i = 31; i >= 0; i--)
				if (cpu->fpr_dw(i) != ref[i])
					bad = i;
			if (bad < 0 && cpu->fpscr() == ref_fpscr && cpu->cr().get() == ref_cr && cpu->pc() == ref_pc)
				continue;
			int &set_failed = dead ? failed_dead : zero ? failed_zero : failed;
			if (set_failed++ < 6) {
				fprintf(stderr, "ISA-TEST: FAIL fp-chains case %d with fpscr %08x: fpscr %08x (interpreter %08x), cr %08x (%08x), pc %08x (%08x)",
						n, fpscr, cpu->fpscr(), ref_fpscr, cpu->cr().get(), ref_cr, cpu->pc(), ref_pc);
				if (bad >= 0)
					fprintf(stderr, ", f%d %08x%08x (%08x%08x)", bad, (uint32)(cpu->fpr_dw(bad) >> 32), (uint32)cpu->fpr_dw(bad),
							(uint32)(ref[bad] >> 32), (uint32)ref[bad]);
				fprintf(stderr, "\nISA-TEST:   code");
				for (int i = 0; i <= len; i++)
					fprintf(stderr, " %08x", seq[i]);
				fprintf(stderr, "\nISA-TEST:   f0 to f%d", FPRS - 1);
				for (int i = 0; i < FPRS; i++)
					fprintf(stderr, " %08x%08x", (uint32)(in[i] >> 32), (uint32)in[i]);
				fprintf(stderr, "\n");
			}
		}
	}
	#undef ISA_FA
	#undef ISA_RND
	fesetround(isa_fe_modes[0]);
	feclearexcept(FE_ALL_EXCEPT);
	for (uint32 a = 0; a < ISA_SLOT; a += 4)
		WriteMacInt32(code + a, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: fp-chains: %d cases, %d fail\n", (int)CASES, failed);
	fprintf(stderr, "ISA-TEST: fp-chains: zeros: %d cases, %d fail\n", (int)ZERO_CASES, failed_zero);
	fprintf(stderr, "ISA-TEST: fp-chains: dead records: %d cases, %d fail\n", (int)DEAD_CASES, failed_dead);
	return failed + failed_zero + failed_dead;
}

// int-chains: 40000 runs of up to sixteen instructions drawn by a fixed
// generator: integer arithmetic with and without OE and Rc, the carrying
// and extended forms, logical operations, shifts and rotates, compares
// into every CR field, the CR's logical operations and moves, mtxer,
// mfxer, mcrxr and mfcr, and conditional branches forward (on a CR bit,
// on CTR, or both; to a place in the run or its end; bc and bclr, with
// LR at the run's end). Results feed later operands. Compiled code keeps
// CR0, CA and the other flags in host registers and builds them late,
// and branches on them; this checks that what the interpreter leaves is
// there whenever something looks. The compiled run must leave every GPR,
// the CR, XER, CTR, LR and the pc as the interpreter's run leaves them;
// nothing here says which is right. Branches only go forward, so every
// run ends. Returns the cases that fail (none without a JIT).
int isa_tester::check_int_chains(const bool *legs, uint32 code)
{
	if (!legs[LEG_INTERP] || !jit_avail || !(legs[LEG_JIT] || legs[LEG_JIT_BLOCK])) {
		fprintf(stderr, "ISA-TEST: int-chains: no JIT leg; not run\n");
		return 0;
	}
	enum { CASES = 40000, MAX_LEN = 16 };
	static const uint32 regs[] = { 0, 3, 4, 5, 6, 7, 8, 9, 10 };
	static const uint32 ctrs[] = { 0, 1, 2, 3, 0x80000000, 0xffffffff };
	static const uint16 imms[] = { 0, 1, 2, 0x1f, 0x7fff, 0x8000, 0x8001, 0xfffe, 0xffff };
	uint32 rng = 0x6d2b79f5;
	#define ISA_RND() (rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5, rng)
	#define ISA_R(x) regs[(x) % ISA_N(regs)]
	int failed = 0;
	for (int n = 0; n < CASES; n++) {
		uint32 seq[MAX_LEN + 1];
		const int len = 2 + ISA_RND() % (MAX_LEN - 1);
		for (int i = 0; i < len; i++) {
			const uint32 r = ISA_RND(), r2 = ISA_RND();
			const uint32 d = ISA_R(r >> 4), a = ISA_R(r >> 8), b = ISA_R(r >> 12);
			const uint32 rc = (r >> 16) & 1, oe = (r >> 17) & 1;
			const uint32 imm = (r2 & 3) ? imms[(r2 >> 2) % ISA_N(imms)] : (r2 >> 16);
			const uint32 pick = r % 100;
			if (pick < 26) {
				// XO-form: add addc adde addze addme subf subfc subfe subfze subfme neg mullw mulhw mulhwu divw divwu
				static const uint32 xo[] = { 266, 10, 138, 202, 234, 40, 8, 136, 200, 232, 104, 235, 75, 11, 491, 459 };
				const uint32 x = xo[(r >> 18) % ISA_N(xo)];
				const uint32 o = (x == 75 || x == 11) ? 0 : oe;	// mulhw and mulhwu have no OE form
				const uint32 bb = (x == 202 || x == 234 || x == 200 || x == 232 || x == 104) ? 0 : b;	// no rB
				seq[i] = (31u << 26) | (d << 21) | (a << 16) | (bb << 11) | (o << 10) | (x << 1) | rc;
			}
			else if (pick < 40) {
				// D-form: addi addis addic addic. subfic mulli andi. andis. ori oris xori xoris
				static const uint32 op[] = { 14, 15, 12, 13, 8, 7, 28, 29, 24, 25, 26, 27 };
				const uint32 p = op[(r >> 18) % ISA_N(op)];
				seq[i] = p >= 24 ? (p << 26) | (a << 21) | (d << 16) | imm : (p << 26) | (d << 21) | (a << 16) | imm;
			}
			else if (pick < 54) {
				// X-form, rS rA rB: and andc or orc xor nand nor eqv slw srw sraw, and srawi extsb extsh cntlzw
				static const uint32 xo[] = { 28, 60, 444, 412, 316, 476, 124, 284, 24, 536, 792, 824, 954, 922, 26 };
				const uint32 x = xo[(r >> 18) % ISA_N(xo)];
				const uint32 bb = x == 824 ? (r2 >> 8) & 31 : x >= 900 || x == 26 ? 0 : b;
				seq[i] = (31u << 26) | (a << 21) | (d << 16) | (bb << 11) | (x << 1) | rc;
			}
			else if (pick < 62) {
				// rlwinm rlwimi rlwnm
				static const uint32 op[] = { 21, 20, 23 };
				const uint32 p = op[(r >> 18) % 3];
				const uint32 sh = p == 23 ? b : (r2 >> 4) & 31;
				seq[i] = (p << 26) | (a << 21) | (d << 16) | (sh << 11) | (((r2 >> 9) & 31) << 6) | (((r2 >> 14) & 31) << 1) | rc;
			}
			else if (pick < 75) {
				// cmp cmpl cmpi cmpli into any CR field
				const uint32 crf = (r >> 18) & 7;
				switch ((r >> 21) & 3) {
				case 0: seq[i] = (31u << 26) | (crf << 23) | (a << 16) | (b << 11); break;
				case 1: seq[i] = (31u << 26) | (crf << 23) | (a << 16) | (b << 11) | (32 << 1); break;
				case 2: seq[i] = (11u << 26) | (crf << 23) | (a << 16) | imm; break;
				default: seq[i] = (10u << 26) | (crf << 23) | (a << 16) | imm; break;
				}
			}
			else if (pick < 82) {
				// crand cror crxor crnand crnor creqv crandc crorc, mcrf
				static const uint32 xo[] = { 257, 449, 193, 225, 33, 289, 129, 417, 0 };
				const uint32 x = xo[(r >> 18) % ISA_N(xo)];
				seq[i] = x ? (19u << 26) | ((r2 & 31) << 21) | (((r2 >> 5) & 31) << 16) | (((r2 >> 10) & 31) << 11) | (x << 1)
				           : (19u << 26) | ((r2 & 7) << 23) | (((r2 >> 3) & 7) << 18);
			}
			else if (pick < 89) {
				switch ((r >> 18) % 5) {
				case 0: seq[i] = (31u << 26) | (a << 21) | (1 << 16) | (467 << 1); break;			// mtxer rA
				case 1: seq[i] = (31u << 26) | (d << 21) | (1 << 16) | (339 << 1); break;			// mfxer rD
				case 2: seq[i] = (31u << 26) | ((r2 & 7) << 23) | (512 << 1); break;				// mcrxr
				case 3: seq[i] = (31u << 26) | (d << 21) | (19 << 1); break;						// mfcr rD
				default: seq[i] = (31u << 26) | (a << 21) | (((r2 >> 3) & 0xff) << 12) | (144 << 1); break;	// mtcrf
				}
			}
			else {
				// bc to the next instruction but up to two, or the end; bclr to the end (LR)
				static const uint32 bos[] = { 4, 12, 4, 12, 16, 18, 0, 2, 8, 10, 20 };
				const uint32 bo0 = bos[(r >> 18) % ISA_N(bos)];
				const uint32 bo = bo0 | (bo0 == 20 ? 0 : (r2 >> 20) & 1);	// the hint bit, not in 1z1zz
				const uint32 bi = r2 & 31;
				if ((r2 >> 5) % 4 == 0)
					seq[i] = (19u << 26) | (bo << 21) | (bi << 16) | (16 << 1);
				else {
					int to = i + 1 + (int)((r2 >> 7) % 3);
					if ((r2 >> 9) % 4 == 0 || to > len)
						to = len;
					seq[i] = (16u << 26) | (bo << 21) | (bi << 16) | ((uint32)(4 * (to - i)) & 0xfffc);
				}
			}
		}
		seq[len] = POWERPC_EXEC_RETURN;
		for (uint32 x = 0; x < ISA_SLOT; x += 4)
			WriteMacInt32(code + x, POWERPC_EXEC_RETURN);
		for (int i = 0; i <= len; i++)
			WriteMacInt32(code + 4 * i, seq[i]);
		flush();
		uint32 in[ISA_N(regs)];
		for (int i = 0; i < ISA_N(regs); i++) {
			const uint32 r = ISA_RND();
			in[i] = r & 1 ? isa_edge_gpr[(r >> 1) % ISA_N(isa_edge_gpr)] : ISA_RND();
		}
		const uint32 r0 = ISA_RND();
		const uint32 cr_in = ISA_RND();
		const uint32 xer_in = (r0 & 0xe0000000) | ((r0 >> 8) & 0x7f);
		const uint32 ctr_in = r0 & 0x100 ? ctrs[(r0 >> 9) % ISA_N(ctrs)] : (r0 >> 12) & 7;
		uint32 ref[32];
		uint32 ref_cr = 0, ref_xer = 0, ref_ctr = 0, ref_lr = 0, ref_pc = 0;
		for (int l = 0; l < 2; l++) {
			select_jit(l == 1);
			for (int i = 0; i < 32; i++)
				cpu->gpr(i) = 0x5a5a0000 + i;
			for (int i = 0; i < ISA_N(regs); i++)
				cpu->gpr(regs[i]) = in[i];
			cpu->cr().set(cr_in);
			cpu->xer().set(xer_in);
			cpu->ctr() = ctr_in;
			cpu->lr() = code + 4 * len;
			cpu->execute(code);
			if (l == 0) {
				for (int i = 0; i < 32; i++)
					ref[i] = cpu->gpr(i);
				ref_cr = cpu->cr().get(); ref_xer = cpu->xer().get();
				ref_ctr = cpu->ctr(); ref_lr = cpu->lr(); ref_pc = cpu->pc();
				continue;
			}
			int bad = -1;
			for (int i = 31; i >= 0; i--)
				if (cpu->gpr(i) != ref[i])
					bad = i;
			if (bad < 0 && cpu->cr().get() == ref_cr && cpu->xer().get() == ref_xer
				&& cpu->ctr() == ref_ctr && cpu->lr() == ref_lr && cpu->pc() == ref_pc)
				continue;
			if (failed++ < 6) {
				fprintf(stderr, "ISA-TEST: FAIL int-chains case %d: cr %08x (interpreter %08x), xer %08x (%08x), "
						"ctr %08x (%08x), lr %08x (%08x), pc %08x (%08x)",
						n, cpu->cr().get(), ref_cr, cpu->xer().get(), ref_xer, cpu->ctr(), ref_ctr,
						cpu->lr(), ref_lr, cpu->pc(), ref_pc);
				if (bad >= 0)
					fprintf(stderr, ", r%d %08x (%08x)", bad, cpu->gpr(bad), ref[bad]);
				fprintf(stderr, "\nISA-TEST:   code");
				for (int i = 0; i <= len; i++)
					fprintf(stderr, " %08x", seq[i]);
				fprintf(stderr, "\nISA-TEST:   r0 r3 to r10");
				for (int i = 0; i < ISA_N(regs); i++)
					fprintf(stderr, " %08x", in[i]);
				fprintf(stderr, ", cr %08x, xer %08x, ctr %08x\n", cr_in, xer_in, ctr_in);
			}
		}
	}
	#undef ISA_R
	#undef ISA_RND
	for (uint32 x = 0; x < ISA_SLOT; x += 4)
		WriteMacInt32(code + x, POWERPC_EXEC_RETURN);
	flush();
	fprintf(stderr, "ISA-TEST: int-chains: %d cases, %d fail\n", (int)CASES, failed);
	return failed;
}

int isa_tester::main(const char *mode_name)
{
	enum { CHECK, RECORD, DUMP } mode;
	if (strcmp(mode_name, "check") == 0)
		mode = CHECK;
	else if (strcmp(mode_name, "record") == 0)
		mode = RECORD;
	else if (strcmp(mode_name, "dump") == 0)
		mode = DUMP;
	else {
		fprintf(stderr, "ISA-TEST: SS_ISA_TEST is check, record or dump, not %s\n", mode_name);
		return 2;
	}
	const char *file = getenv("SS_ISA_FILE");
	const char *exc_file = getenv("SS_ISA_EXCEPTIONS");
	const char *only = getenv("SS_ISA_ONLY");
	const char *legs_env = getenv("SS_ISA_LEGS");
	if (only && !*only)
		only = NULL;
	if (mode != DUMP && (file == NULL || !*file)) {
		fprintf(stderr, "ISA-TEST: SS_ISA_FILE names the baseline\n");
		return 2;
	}
	if (mode == DUMP && only == NULL) {
		fprintf(stderr, "ISA-TEST: dump needs SS_ISA_ONLY (instructions, as globs)\n");
		return 2;
	}
	// SS_ISA_SHIFT=n moves the code and the window up n * 16 KB: the
	// results must not change
	const char *shift_env = getenv("SS_ISA_SHIFT");
	const uint32 shift = shift_env && *shift_env ? (uint32)strtoul(shift_env, NULL, 0) * 0x4000 : 0;
	if (RAMSize < 0x400000 || shift > RAMSize - 0x400000) {
		fprintf(stderr, "ISA-TEST: needs 4 MB of RAM or more, beyond SS_ISA_SHIFT's\n");
		return 2;
	}
	win = RAMBase + shift + 0x204000 - ISA_WIN_SIZE / 2;
	code = RAMBase + shift + 0x100000;
	if (shift)
		fprintf(stderr, "ISA-TEST: SS_ISA_SHIFT: code and window %u KB up\n", shift / 1024);

#if PPC_A64_JIT
	jit_avail = ppc_jit_a64_enabled;
#elif PPC_ENABLE_JIT
	jit_avail = cpu->use_jit;		// prefs: jit
#else
	jit_avail = false;
#endif

	// This host, and the legs to run
#if defined(__APPLE__)
	std::string engine = "macos";
#elif defined(_WIN32)
	std::string engine = "windows";
#elif defined(__linux__)
	std::string engine = "linux";
#else
	std::string engine = "unix";
#endif
#if defined(__aarch64__)
	engine += "-arm64";
#elif defined(__x86_64__)
	engine += "-x86_64";
	// Multiply-adds rounded twice (a host without FMA3, or SS_FMADD=twice):
	// exceptions.txt names such a host apart
	if (mathlib_fmadd_way() == MATHLIB_FMA_TWICE)
		engine += "-twice";
#elif defined(__i386__)
	engine += "-x86";
#else
	engine += "-other";
#endif
	bool legs[LEG_COUNT] = { true, mode != DUMP, false, false };
	if (legs_env && *legs_env) {
		legs[LEG_INTERP_BLOCK] = false;
		for (int l = 0; l < LEG_COUNT; l++)
			if (l != LEG_INTERP && isa_glob_list(legs_env, isa_leg_names[l]))
				legs[l] = true;
	} else if (mode == CHECK && jit_avail)
		legs[LEG_JIT] = legs[LEG_JIT_BLOCK] = true;
	if ((legs[LEG_JIT] || legs[LEG_JIT_BLOCK]) && !jit_avail) {
		fprintf(stderr, "ISA-TEST: the JIT is off (prefs: jit), or this build has none\n");
		return 2;
	}
	if (mode == RECORD)
		legs[LEG_JIT] = legs[LEG_JIT_BLOCK] = false;	// The baseline is the interpreter's
	{
		std::string l;
		for (int i = 0; i < LEG_COUNT; i++)
			if (legs[i])
				l += std::string(" ") + isa_leg_names[i];
		fprintf(stderr, "ISA-TEST: %s on %s; legs:%s\n", mode_name, engine.c_str(), l.c_str());
	}

	// A taken trap and sc go the illegal instruction's way, which stops the
	// emulator without ignoreillegal. The test steps over them and counts
	// them here, whatever the prefs say; the emulator exits after the test.
	PrefsReplaceBool("ignoreillegal", true);
	StrictModeSet(false);
	sheepshaver_cpu::illegal_observer = isa_illegal_seen;

	int errors = coverage();

	// Exceptions cover the legs compared with the baseline, and the long
	// routine's own check (HOST/interp-block): a host whose interpreter
	// changes what the routine's fmr copies, for one
	std::vector<isa_exception> exc;
	if (mode != RECORD && exc_file && *exc_file)
		isa_read_exceptions(exc_file, exc);
	std::map<std::string, const isa_exception *> block_excepted;
	size_t block_details = 0;	// the long routine's faults have their own room in details

	// The absolute branches' target, in low memory
	{
		const uint32 stub[] = { ISA_CROR(2), ISA_CROR(26), POWERPC_EXEC_RETURN };
		for (int i = 0; i < 3; i++)
			WriteMacInt32(ISA_ABS + 4 * i, stub[i]);
		for (int i = 0; i < 3; i++)
			if (ReadMacInt32(ISA_ABS + 4 * i) != stub[i]) {
				fprintf(stderr, "ISA-TEST: TEST FAULT: low memory at %08x does not keep what is written there\n", ISA_ABS);
				return 2;
			}
	}
	// Every leg must stop with pc at the EXEC_RETURN: isa_state::exit
	// depends on it
	WriteMacInt32(code, ISA_CROR(2));
	WriteMacInt32(code + 4, POWERPC_EXEC_RETURN);
	flush();
	for (int l = 0; l < LEG_COUNT; l++) {
		if (!legs[l])
			continue;
		select_jit(jit_avail && l >= LEG_JIT);
		cpu->execute(code);
		if (cpu->pc() != code + 4) {
			fprintf(stderr, "ISA-TEST: TEST FAULT: %s stops with pc %08x after an EXEC_RETURN at %08x\n",
					isa_leg_names[l], cpu->pc(), code + 4);
			return 2;
		}
	}

	// The sequences, each with how often the fast FP handlers ran in it
	int seq_fails = 0;
	fast_note(NULL);
#define ISA_SEQ(name, call) \
	if (mode != DUMP && (!only || isa_glob_list(only, name))) { \
		seq_fails += call; \
		fast_note(name); \
	}
	ISA_SEQ("lfs+mffs", check_snan_loads(legs, code, win))
	ISA_SEQ("fp-pairs", check_fp_records(legs, code))
	ISA_SEQ("fp-adjusted", check_fp_adjusted(legs, code))
	ISA_SEQ("fp-fprf", check_fp_fprf(legs, code, win))
	ISA_SEQ("fpscr-moves", check_fpscr_moves(legs, code))
	ISA_SEQ("pk-switch", check_pk_switch(legs, code))
	ISA_SEQ("pk-enables", check_pk_enables(legs, code))
#undef ISA_SEQ
	// fp-chains compares the JIT with the interpreter: an exception for the
	// row "fp-chains", class "seq", on this host's jit leg stands for a
	// known difference between the two
	if (mode != DUMP && (!only || isa_glob_list(only, "fp-chains"))) {
		const int chain_fails = check_fp_chains(legs, code, win);
		const isa_exception *ex = chain_fails ? isa_find_exception(exc, "fp-chains seq", engine + "/" + isa_leg_names[LEG_JIT]) : NULL;
		if (ex)
			fprintf(stderr, "ISA-TEST: fp-chains: excepted here: %s\n", ex->reason.c_str());
		else
			seq_fails += chain_fails;
		fast_note("fp-chains");
	}
	// int-chains, the same for the integer unit: "int-chains seq"
	if (mode != DUMP && (!only || isa_glob_list(only, "int-chains"))) {
		const int chain_fails = check_int_chains(legs, code);
		const isa_exception *ex = chain_fails ? isa_find_exception(exc, "int-chains seq", engine + "/" + isa_leg_names[LEG_JIT]) : NULL;
		if (ex)
			fprintf(stderr, "ISA-TEST: int-chains: excepted here: %s\n", ex->reason.c_str());
		else
			seq_fails += chain_fails;
	}

	isa_lines got[LEG_COUNT];
	std::vector<isa_detail> details;
	std::map<std::string, bool> detail_seen;
	// For each JIT leg: rows whose routines all compiled, some, none
	int jit_rows[LEG_COUNT][3] = { { 0 } };
	std::string jit_some[LEG_COUNT], jit_none[LEG_COUNT];
	int rows_run = 0, total_cases = 0;
	const int n_rows = ISA_N(isa_rows);
	for (int ri = 0; ri < n_rows; ri++) {
		const isa_row &r = isa_rows[ri];
		const std::string rkey = isa_row_key(r);
		if (only && !isa_glob_list(only, rkey.c_str()))
			continue;
		rows_run++;
		int n_shapes;
		const isa_shape *shapes = isa_layout_shapes(r.layout, &n_shapes);
		const int n_imm = isa_imm_count(r.imm);
		const int n_cases = n_imm == 1 ? 32 : (64 / n_imm > 4 ? 64 / n_imm : 4);
		const bool ext = isa_ext(r);
		begin_row(r);

		// The routines, a slot each, filled with EXEC_RETURN: [op] at
		// ISA_ALONE, the long one at ISA_LONG
		const int n_routines = n_shapes * n_imm;
		if ((uint32)n_routines * ISA_SLOT > win - code) {
			fprintf(stderr, "ISA-TEST: TEST FAULT %s: its %d routines do not fit below the window\n", rkey.c_str(), n_routines);
			return 2;
		}
		std::vector<uint32> ops(n_routines), long_op(n_routines), long_end(n_routines);
		std::vector<int> op_index(n_routines);
		for (int s = 0; s < n_shapes; s++) {
			for (int i = 0; i < n_imm; i++) {
				const int ix = s * n_imm + i;
				const uint32 slot = code + ix * ISA_SLOT;
				const uint32 op = isa_encode(r, shapes[s], i);
				ops[ix] = op;
				for (uint32 a = 0; a < ISA_SLOT; a += 4)
					WriteMacInt32(slot + a, POWERPC_EXEC_RETURN);
				WriteMacInt32(slot + ISA_ALONE, op);
				uint32 p = slot + ISA_LONG;
				#define ISA_EMIT(x) do { WriteMacInt32(p, (x)); p += 4; } while (0)
				ISA_EMIT(ISA_OR(29) | 1);			// or. r29,r29,r29
				if (ext) {
					// or rX,rX,rX for each GPR read, fmr for each FPR; the
					// op; the same for what it writes
					isa_ops o;
					isa_ext_ops(r, shapes[s], o);
					bool done[32] = { false };
					for (int j = 0; j < o.nga; j++)
						if (!done[o.ga[j]]) {
							done[o.ga[j]] = true;
							ISA_EMIT(ISA_OR(o.ga[j]));
						}
					bool fdone[32] = { false };
					for (int j = 0; j < o.nfv; j++)
						if (!fdone[o.fv[j]]) {
							fdone[o.fv[j]] = true;
							ISA_EMIT(ISA_FMR(o.fv[j]));
						}
					op_index[ix] = (p - (slot + ISA_LONG)) / 4;
					long_op[ix] = p;
					ISA_EMIT(op);
					for (int j = 0; j < o.ngd; j++)
						if (j == 0 || o.gd[j] != o.gd[0])
							ISA_EMIT(ISA_OR(o.gd[j]));
					if (o.fd >= 0)
						ISA_EMIT(ISA_FMR(o.fd));
				} else {
					int vs[4], gs[2];
					const int nvs = isa_vr_sources(r, shapes[s], vs), ngs = isa_gpr_sources(r, shapes[s], gs);
					for (int j = 0; j < nvs; j++) {
						bool dup = false;
						for (int m = 0; m < j; m++)
							dup |= vs[m] == vs[j];
						if (!dup)
							ISA_EMIT(ISA_VOR(vs[j]));
					}
					for (int j = 0; j < ngs; j++)
						if (j == 0 || gs[1] != gs[0])
							ISA_EMIT(ISA_OR(gs[j]));
					op_index[ix] = (p - (slot + ISA_LONG)) / 4;
					long_op[ix] = p;
					ISA_EMIT(op);
					const int d = isa_vr_dest(r, shapes[s]);
					if (d >= 0)
						ISA_EMIT(ISA_VOR(d));
				}
				ISA_EMIT(ISA_CROR(2));
				ISA_EMIT(ISA_CROR(26));
				long_end[ix] = p;
				ISA_EMIT(POWERPC_EXEC_RETURN);
				#undef ISA_EMIT
				// A branch's targets: 0x40 after and before the op, in both
				// routines
				if (isa_branch(r)) {
					const uint32 at[2] = { slot + ISA_ALONE, long_op[ix] };
					for (int m = 0; m < 2; m++)
						for (int dir = 0; dir < 2; dir++) {
							const uint32 t = dir ? at[m] - 0x40 : at[m] + 0x40;
							WriteMacInt32(t, ISA_CROR(2));
							WriteMacInt32(t + 4, ISA_CROR(26));
							WriteMacInt32(t + 8, POWERPC_EXEC_RETURN);
						}
				}
			}
		}
		flush();

		// Whether the JIT compiled each routine: once, in the first class
		int n_compiled[LEG_COUNT] = { 0 };
		int first_class = 0;
		while (!(r.classes & (1 << first_class)))
			first_class++;
		for (int c = 0; c < IC_COUNT; c++) {
			if (!(r.classes & (1 << c)))
				continue;
			const std::string key = rkey + " " + isa_class_names[c];
			uint64 h[LEG_COUNT];
			for (int l = 0; l < LEG_COUNT; l++)
				h[l] = ISA_FNV_BASIS;
			int total = 0;
			for (int s = 0; s < n_shapes; s++) {
				cur_win = isa_cwin(r, shapes[s], win);
				cur_mftb = r.layout == IL_MFTB ? shapes[s].d : -1;
				for (int i = 0; i < n_imm; i++) {
					const int ix = s * n_imm + i;
					const uint32 alone = code + ix * ISA_SLOT + ISA_ALONE, block = code + ix * ISA_SLOT + ISA_LONG;
					char seed[128];
					snprintf(seed, sizeof(seed), "%s %s %d", key.c_str(), shapes[s].name, i);
					isa_rng g;
					g.s = isa_fnv_str(seed);
					for (int k = 0; k < n_cases; k++) {
						static isa_state in, out[LEG_COUNT];
						// The GPRs that hold window addresses, before and after
						uint32 bias_in[32], bias_out[32];
						preset(r, shapes[s], c, k, i, g, in, bias_in);
						memcpy(bias_out, bias_in, sizeof(bias_out));
						if (ext) {
							bool w[32];
							isa_written(r, shapes[s], i, in.xer, w);
							for (int m = 0; m < 32; m++)
								if (w[m])
									bias_out[m] = 0;
							if (isa_role(r)[1] == FR_GAU)
								bias_out[shapes[s].a] = cur_win;
						}
						for (int l = 0; l < LEG_COUNT; l++) {
							if (!legs[l])
								continue;
							const bool lone = l == LEG_INTERP || l == LEG_JIT;
							run(l, lone ? alone : block, lone ? alone : long_op[ix], lone ? alone + 4 : long_end[ix], in, out[l]);
							h[l] = isa_digest(h[l], out[l], bias_out, ext);
							if (l == LEG_INTERP && ext) {
								const char *why = guard(r, shapes[s], i, in, out[l]);
								if (why) {
									errors++;
									if (!detail_seen[key + " guard"]) {
										detail_seen[key + " guard"] = true;
										fprintf(stderr, "ISA-TEST: TEST FAULT %s: %s (shape %s, imm %d, case %d, op %08x)\n",
												key.c_str(), why, shapes[s].name, i, k, ops[ix]);
										print_inputs("ISA-TEST:      ", r, shapes[s], ops[ix], in, bias_in);
										isa_print_diff("in", in, "out", out[l], bias_in, bias_out);
									}
								}
							}
							if (l != LEG_INTERP && memcmp(&out[l], &out[LEG_INTERP], sizeof(isa_state))) {
								const std::string dk = key + " " + isa_leg_names[l];
								const isa_exception *bx = NULL;
								if (l == LEG_INTERP_BLOCK) {
									bx = isa_find_exception(exc, key, engine + "/" + isa_leg_names[l]);
									if (bx)
										block_excepted[key] = bx;
									else
										errors++;
								}
								const bool room = l == LEG_INTERP_BLOCK ? block_details < 32 : details.size() - block_details < 64;
								if (!bx && !detail_seen[dk] && room) {
									detail_seen[dk] = true;
									if (l == LEG_INTERP_BLOCK)
										block_details++;
									isa_detail dt;
									dt.key = key;
									dt.leg = l;
									char where[96];
									snprintf(where, sizeof(where), "shape %s, imm %d, case %d", shapes[s].name, i, k);
									dt.where = where;
									dt.op = ops[ix];
									dt.row = ri;
									dt.shape = s;
									dt.in = in;
									dt.ref = out[LEG_INTERP];
									dt.got = out[l];
									memcpy(dt.bias_in, bias_in, sizeof(bias_in));
									memcpy(dt.bias_out, bias_out, sizeof(bias_out));
									details.push_back(dt);
								}
							}
							if (k == 0 && c == first_class) {
								if (l == LEG_JIT)
									n_compiled[l] += compiled(alone, 0);
								if (l == LEG_JIT_BLOCK)
									n_compiled[l] += compiled(block, op_index[ix]);
							}
						}
						if (mode == DUMP) {
							char name[ISA_NAME_SIZE], va[ISA_VALUE_SIZE], vb[ISA_VALUE_SIZE];
							fprintf(stderr, "ISA-DUMP: %s %s #%d op %08x\n", key.c_str(), seed + key.size() + 1, k, ops[ix]);
							print_inputs("ISA-DUMP:  ", r, shapes[s], ops[ix], in, bias_in);
							for (int l = 0; l < LEG_COUNT; l++) {
								if (!legs[l])
									continue;
								std::string changes;
								for (int e = 0; e < ISA_EL_COUNT; e++) {
									isa_element(in, bias_in, e, name, va);
									isa_element(out[l], bias_out, e, name, vb);
									if (strcmp(va, vb)) {
										changes += " ";
										changes += name;
										changes += "=";
										changes += vb;
									}
								}
								fprintf(stderr, "ISA-DUMP:   out %s:%s\n", isa_leg_names[l], changes.empty() ? " (no change)" : changes.c_str());
							}
						}
						total++;
					}
				}
			}
			total_cases += total;
			for (int l = 0; l < LEG_COUNT; l++)
				if (legs[l] && l != LEG_INTERP_BLOCK) {
					isa_line line;
					line.ncases = total;
					line.digest = h[l];
					got[l][key] = line;
				}
		}
		for (int l = LEG_JIT; l <= LEG_JIT_BLOCK; l++) {
			if (!legs[l])
				continue;
			if (n_compiled[l] == n_routines)
				jit_rows[l][0]++;
			else if (n_compiled[l]) {
				char part[32];
				snprintf(part, sizeof(part), " (%d of %d)", n_compiled[l], n_routines);
				jit_rows[l][1]++;
				jit_some[l] += " " + rkey + part;
			} else {
				jit_rows[l][2]++;
				jit_none[l] += " " + rkey;
			}
		}
	}
	select_jit(jit_avail);
	fprintf(stderr, "ISA-TEST: %d rows, %d cases\n", rows_run, total_cases);
	fast_note("the rows");
	// The fast handlers must not have stopped (fp_enables_set's limit of
	// drops) unless SS_FP_FAST=0 stopped them: the rows and sequences after
	// would then test only the full ones
	const char *fast_env = getenv("SS_FP_FAST");
	if (cpu->fp_fast_stopped() && !(fast_env && atoi(fast_env) == 0)) {
		fprintf(stderr, "ISA-TEST: FAIL fp-fast: the FP handlers for OE and UE clear stopped during the test\n");
		seq_fails++;
	}
#if PPC_ENABLE_JIT
	// A dyngen block runs every op: as its own code, or as a call to the
	// interpreter's handler for the ops it does not translate
	const char *jit_name = "the dyngen JIT ran", *jit_left = "ran no JIT block for it";
#else
	const char *jit_name = "the JIT compiled", *jit_left = "left it to the interpreter";
#endif
	for (int l = LEG_JIT; l <= LEG_JIT_BLOCK; l++) {
		if (!legs[l])
			continue;
		fprintf(stderr, "ISA-TEST: %s: of %d rows, %s the op %s in %d, in some routines in %d, "
				"and %s in %d\n", isa_leg_names[l], rows_run, jit_name,
				l == LEG_JIT ? "alone in its block" : "inside a longer block", jit_rows[l][0], jit_rows[l][1],
				jit_left, jit_rows[l][2]);
		if (!jit_some[l].empty())
			fprintf(stderr, "ISA-TEST: %s: some routines:%s\n", isa_leg_names[l], jit_some[l].c_str());
		if (!jit_none[l].empty())
			fprintf(stderr, "ISA-TEST: %s: interpreted:%s\n", isa_leg_names[l], jit_none[l].c_str());
	}

	// The long routine must change nothing but what the op does
	for (size_t i = 0; i < details.size(); i++) {
		const isa_detail &dt = details[i];
		if (dt.leg != LEG_INTERP_BLOCK)
			continue;
		fprintf(stderr, "ISA-TEST: TEST FAULT %s: the long routine, interpreted, differs from the op alone (%s, op %08x)\n",
				dt.key.c_str(), dt.where.c_str(), dt.op);
		int ns;
		const isa_shape *shapes = isa_layout_shapes(isa_rows[dt.row].layout, &ns);
		print_inputs("ISA-TEST:      ", isa_rows[dt.row], shapes[dt.shape], dt.op, dt.in, dt.bias_in);
		isa_print_diff("alone", dt.ref, "long", dt.got, dt.bias_out);
	}
	for (std::map<std::string, const isa_exception *>::const_iterator i = block_excepted.begin(); i != block_excepted.end(); ++i)
		fprintf(stderr, "ISA-TEST: excepted %s %s/%s: %s\n", i->first.c_str(), engine.c_str(),
				isa_leg_names[LEG_INTERP_BLOCK], i->second->reason.c_str());

	if (mode == DUMP)
		return errors ? 2 : 0;

	if (mode == RECORD) {
		if (errors) {
			fprintf(stderr, "ISA-TEST: %d faults in the test itself; nothing recorded\n", errors);
			return 2;
		}
		if (seq_fails) {
			fprintf(stderr, "ISA-TEST: lfs+mffs, fp-pairs, fp-adjusted, fp-fprf or fp-chains fails on the interpreter; nothing recorded\n");
			return 1;
		}
		isa_lines old, out;
		const bool had = isa_read_lines(file, old);
		if (only)
			out = old;
		int changed = 0, added = 0, removed = 0;
		const isa_lines &now = got[LEG_INTERP];
		for (isa_lines::const_iterator i = now.begin(); i != now.end(); ++i) {
			isa_lines::const_iterator o = old.find(i->first);
			if (o == old.end()) {
				if (had)
					fprintf(stderr, "ISA-TEST: ADDED %s %s\n", i->first.c_str(), isa_line_text(i->second).c_str());
				added++;
			} else if (o->second.ncases != i->second.ncases || o->second.digest != i->second.digest) {
				fprintf(stderr, "ISA-TEST: CHANGED %s: was %s, now %s\n", i->first.c_str(),
						isa_line_text(o->second).c_str(), isa_line_text(i->second).c_str());
				changed++;
			}
			out[i->first] = i->second;
		}
		if (!only)
			for (isa_lines::const_iterator o = old.begin(); o != old.end(); ++o)
				if (now.find(o->first) == now.end()) {
					fprintf(stderr, "ISA-TEST: REMOVED %s\n", o->first.c_str());
					removed++;
				}
		if (!isa_write_lines(file, out)) {
			fprintf(stderr, "ISA-TEST: cannot write %s\n", file);
			return 2;
		}
		fprintf(stderr, "ISA-TEST: recorded %d lines: %d changed, %d added, %d removed\n",
				(int)out.size(), changed, added, removed);
		return 0;
	}

	// Check every leg against the baseline
	isa_lines base;
	if (!isa_read_lines(file, base)) {
		fprintf(stderr, "ISA-TEST: cannot read %s\n", file);
		return 2;
	}
	int fails = seq_fails;
	bool hint = false;
	for (int l = 0; l < LEG_COUNT; l++) {
		if (!legs[l] || l == LEG_INTERP_BLOCK)
			continue;
		const std::string eng = engine + "/" + isa_leg_names[l];
		int match = 0, differ = 0, excepted = 0, added = 0, missing = 0;
		for (isa_lines::const_iterator i = got[l].begin(); i != got[l].end(); ++i) {
			isa_lines::const_iterator b = base.find(i->first);
			if (b == base.end()) {
				fprintf(stderr, "ISA-TEST: NEW %s %s: not in the baseline\n", i->first.c_str(), eng.c_str());
				added++;
				continue;
			}
			if (b->second.ncases == i->second.ncases && b->second.digest == i->second.digest) {
				match++;
				continue;
			}
			const isa_exception *ex = isa_find_exception(exc, i->first, eng);
			if (ex) {
				fprintf(stderr, "ISA-TEST: excepted %s %s: %s\n", i->first.c_str(), eng.c_str(), ex->reason.c_str());
				excepted++;
				continue;
			}
			differ++;
			fprintf(stderr, "ISA-TEST: DIFF %s %s: baseline %s, now %s\n", i->first.c_str(), eng.c_str(),
					isa_line_text(b->second).c_str(), isa_line_text(i->second).c_str());
			for (size_t d = 0; d < details.size(); d++) {
				const isa_detail &dt = details[d];
				if (dt.leg != l || dt.key != i->first)
					continue;
				int ns;
				const isa_shape *shapes = isa_layout_shapes(isa_rows[dt.row].layout, &ns);
				fprintf(stderr, "ISA-TEST:     first case that differs from interp: %s, op %08x\n", dt.where.c_str(), dt.op);
				print_inputs("ISA-TEST:      ", isa_rows[dt.row], shapes[dt.shape], dt.op, dt.in, dt.bias_in);
				isa_print_diff("interp", dt.ref, isa_leg_names[l], dt.got, dt.bias_out);
			}
			if (l == LEG_INTERP)
				hint = true;
		}
		if (!only)
			for (isa_lines::const_iterator b = base.begin(); b != base.end(); ++b)
				if (got[l].find(b->first) == got[l].end()) {
					fprintf(stderr, "ISA-TEST: MISSING %s %s: in the baseline, not run\n", b->first.c_str(), eng.c_str());
					missing++;
				}
		fails += differ + added + missing;
		fprintf(stderr, "ISA-TEST: %s: %d lines match, %d differ, %d excepted, %d new, %d missing\n",
				eng.c_str(), match, differ, excepted, added, missing);
	}
	if (hint)
		fprintf(stderr, "ISA-TEST: the interpreter's results changed. To see which cases, run\n"
				"ISA-TEST:   tests/isa/run.sh dump INSTRUCTION\n"
				"ISA-TEST: on this build and the last good one, and compare the two\n");
	for (size_t e = 0; e < exc.size(); e++) {
		if (exc[e].used)
			continue;
		bool here = false;
		for (int l = 0; l < LEG_COUNT; l++)
			if (legs[l])
				here |= isa_glob_list(exc[e].engine.c_str(), (engine + "/" + isa_leg_names[l]).c_str());
		if (here)
			fprintf(stderr, "ISA-TEST: exception not needed here: %s %s %s\n",
					exc[e].row.c_str(), exc[e].cls.c_str(), exc[e].engine.c_str());
	}
	if (errors)
		fprintf(stderr, "ISA-TEST: %d faults in the test itself\n", errors);
	fprintf(stderr, "ISA-TEST: %s\n", fails || errors ? "FAILED" : "ok");
	return errors ? 2 : fails ? 1 : 0;
}

#undef ISA_N
#undef ISA_V
#undef ISA_X
#undef ISA_CI
#undef ISA_CF
#undef ISA_CM
#undef ISA_CR
#undef ISA_CB
#undef ISA_PO
#undef ISA_XL
#undef ISA_XF
#undef ISA_AS
#undef ISA_SPRF
#undef ISA_OR
#undef ISA_VOR
#undef ISA_CROR
#undef ISA_FMR

#if PPC_ENABLE_JIT
// The dyngen JIT's EXEC_RETURN leaves pc() where the block last synced it:
// the emulator's callers save and restore pc() around execute(), but the
// tests check where each routine stopped. Sync it here, in the tests only.
class isa_test_cpu : public sheepshaver_cpu {
public:
	virtual int compile1(codegen_context_t & cg_context)
	{
		if (cg_context.instr_info->mnemo == PPC_I(SHEEP) && (cg_context.opcode & 0x3f) == 1)
			cg_context.codegen.gen_set_PC_im(cg_context.pc);
		return sheepshaver_cpu::compile1(cg_context);
	}
};
#else
typedef sheepshaver_cpu isa_test_cpu;
#endif

// Called from main(), before the ROM is loaded: SS_ISA_TEST is set
int isa_test_run(void)
{
	if (strcmp(getenv("SS_ISA_TEST"), "bench") == 0)
		return isa_bench_run();
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);
	PVR = 0x000c0000;		// A 7400, as mfspr reads it
	ppc_cpu = new isa_test_cpu();
	StrictModeInit();		// here, not at the first fault, which may be in a signal handler
	const char * const which = getenv("SS_ISA_TEST");
	if (!strcmp(which, "illegal") || !strcmp(which, "trap") || !strcmp(which, "load") || !strcmp(which, "store") || !strcmp(which, "recovered")
		|| !strcmp(which, "lowmem")) {
		// What an illegal instruction does, as the prefs say (tests/fault),
		// and the guest's state after the handler's line when an access
		// cannot be stepped over, as init_emul_ppc has them
		sheepshaver_cpu::watch_illegal();
		sigsegv_set_dump_state(sigsegv_dump_guest_state);
		return ppc_cpu->fault_self_test(getenv("SS_ISA_TEST"));
	}
	isa_tester t(ppc_cpu);
	const int status = t.main(getenv("SS_ISA_TEST"));
	fesetround(FE_TONEAREST);
	feclearexcept(FE_ALL_EXCEPT);
	fflush(stdout);
	fflush(stderr);
	return status;
}
