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
 *    jit           the AArch64 JIT, the same routine, so the op starts
 *                  its own block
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

#include <string>
#include <map>
#include <vector>

enum { ISA_WIN_SIZE = 0x400 };		// The memory window, around a 16 KB boundary

// The state a case sets and reads back
struct isa_state {
	uint32 gpr[32];
	uint64 fpr[32];
	uint32 vr[32][4];		// Words in guest order
	uint32 cr, xer, lr, ctr, fpscr, vscr;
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

// The state's digest; bias[i] is taken from GPR i, which held an address
static uint64 isa_digest(uint64 h, const isa_state &s, const uint32 *bias)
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
};

// Immediates: each value gets its own routine
enum { II_NONE, II_U2, II_U3, II_U4, II_U5, II_S5, II_SH4, II_STRM };

// Input classes
enum { IC_EDGE, IC_RAND, IC_FP, IC_FPX, IC_ALIGN, IC_PAGE, IC_EA, IC_ANY, IC_COUNT };
static const char *const isa_class_names[IC_COUNT] = {
	"edge", "rand", "fp", "fpx", "align", "page", "ea", "any"
};

struct isa_row {
	const char *name;		// As the decode table names it
	const char *variant;	// Or NULL
	uint32 op;				// The opcode with no operand fields
	uint8 layout, imm, classes;
};

#define ISA_V(xo)		((4u << 26) | (xo))
#define ISA_X(xo)		((31u << 26) | ((xo) << 1))
#define ISA_CI			((1 << IC_EDGE) | (1 << IC_RAND))
#define ISA_CF			((1 << IC_FP) | (1 << IC_FPX))
#define ISA_CM			((1 << IC_ALIGN) | (1 << IC_PAGE))
#define ISA_ROW(n, xo, l, i, c)	{ n, NULL, ISA_V(xo), l, i, c }
#define ISA_INT(n, xo)	ISA_ROW(n, xo, IL_DAB, II_NONE, ISA_CI)
#define ISA_FP(n, xo)	ISA_ROW(n, xo, IL_DAB, II_NONE, ISA_CF)
#define ISA_CMP(n, xo, c)	ISA_ROW(n, xo, IL_DAB, II_NONE, c), { n, ".", ISA_V(xo) | 0x400, IL_DAB, II_NONE, c }
#define ISA_MEM(n, xo, l, c)	{ n, NULL, ISA_X(xo), l, II_NONE, c }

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
};

#undef ISA_ROW
#undef ISA_INT
#undef ISA_FP
#undef ISA_CMP
#undef ISA_MEM

// Decode-table entries with no row, and why
static const struct { const char *name, *reason; } isa_exclusions[] = {
	{ "invalid", "not an instruction: the decoder's entry for unknown opcodes" },
	{ "sheep", "the emulator's own opcode; its EXEC_RETURN form ends every routine here" },
};

// Register shapes: VR numbers (GPR numbers for rA and rB), -1 for none.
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

#define ISA_N(a) ((int)(sizeof(a) / sizeof(a[0])))

static const isa_shape *isa_layout_shapes(int layout, int *n)
{
	switch (layout) {
	case IL_DAB: case IL_SLDOI: *n = ISA_N(isa_shapes_dab); return isa_shapes_dab;
	case IL_DB: case IL_DUB: *n = ISA_N(isa_shapes_db); return isa_shapes_db;
	case IL_DABC: *n = ISA_N(isa_shapes_dabc); return isa_shapes_dabc;
	case IL_DSI: case IL_MFVSCR: *n = ISA_N(isa_shapes_d); return isa_shapes_d;
	case IL_MTVSCR: *n = ISA_N(isa_shapes_b); return isa_shapes_b;
	case IL_LOAD: case IL_STORE: case IL_LVS: *n = ISA_N(isa_shapes_mem); return isa_shapes_mem;
	case IL_DST: *n = ISA_N(isa_shapes_dst); return isa_shapes_dst;
	default: *n = ISA_N(isa_shapes_none); return isa_shapes_none;
	}
}

static int isa_imm_count(int imm)
{
	switch (imm) {
	case II_U2: case II_STRM: return 4;
	case II_U3: return 8;
	case II_U4: case II_SH4: return 16;
	case II_U5: case II_S5: return 32;
	default: return 1;
	}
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
	}
	return op;
}

// The VRs the instruction reads
static int isa_vr_sources(const isa_row &r, const isa_shape &s, int out[4])
{
	int n = 0;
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
static const uint32 isa_edge16[] = {
	0x0000, 0x0001, 0x0002, 0x007f, 0x0080, 0x00ff, 0x0100, 0x7ffe, 0x7fff, 0x8000, 0x8001, 0xfffe, 0xffff
};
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
	return (g.below(2) << 31) | ((64 + g.below(127)) << 23) | (g.u32() & 0x7fffff);
}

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
			else if (c == 1)
				v[k] = (g.below(2) << 31) | (g.u32() & 0x7fffff);	// A denormal
			else if (c == 2)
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
// VRs, then CR, XER, LR, CTR, FPSCR, VSCR, then the window in 16 bytes
enum {
	ISA_EL_GPR = 0, ISA_EL_FPR = 32, ISA_EL_VR = 64, ISA_EL_CR = 96, ISA_EL_XER, ISA_EL_LR,
	ISA_EL_CTR, ISA_EL_FPSCR, ISA_EL_VSCR, ISA_EL_MEM, ISA_EL_COUNT = ISA_EL_MEM + ISA_WIN_SIZE / 16
};

enum { ISA_NAME_SIZE = 16, ISA_VALUE_SIZE = 48 };

static void isa_element(const isa_state &s, const uint32 *bias, int e, char *name, char *value)
{
	static const char *const sprs[] = { "cr", "xer", "lr", "ctr", "fpscr", "vscr" };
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
	} else if (e < ISA_EL_MEM) {
		const uint32 v[] = { s.cr, s.xer, s.lr, s.ctr, s.fpscr, s.vscr };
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

// Each element that differs between a and b
static void isa_print_diff(const char *an, const isa_state &a, const char *bn, const isa_state &b, const uint32 *bias)
{
	char name[ISA_NAME_SIZE], va[ISA_VALUE_SIZE], vb[ISA_VALUE_SIZE];
	for (int e = 0; e < ISA_EL_COUNT; e++) {
		isa_element(a, bias, e, name, va);
		isa_element(b, bias, e, name, vb);
		if (strcmp(va, vb))
			fprintf(stderr, "ISA-TEST:       %-8s %s: %s, %s: %s\n", name, an, va, bn, vb);
	}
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
	uint32 bias[32];
};

struct isa_exception {
	std::string row, cls, engine, reason;
	bool used;
};

struct isa_tester {
	sheepshaver_cpu *cpu;
	uint32 win, code;
	bool jit_avail;

	isa_tester(sheepshaver_cpu *c) : cpu(c) { }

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
		cpu->lr() = s.lr;
		cpu->ctr() = s.ctr;
		cpu->fpscr() = s.fpscr;
		cpu->vscr().set(s.vscr);
		memcpy(Mac2HostAddr(win), s.mem, ISA_WIN_SIZE);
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
		s.lr = cpu->lr();
		s.ctr = cpu->ctr();
		s.fpscr = cpu->fpscr();
		s.vscr = cpu->vscr().get();
		memcpy(s.mem, Mac2HostAddr(win), ISA_WIN_SIZE);
	}

	void run(int leg, uint32 routine, const isa_state &in, isa_state &out)
	{
#if PPC_A64_JIT
		ppc_jit_a64_enabled = jit_avail && leg >= LEG_JIT;
#endif
		set(in);
		cpu->execute(routine);
		get(out);
	}

	// Did the JIT compile the routine up to and including op_index?
	bool compiled(uint32 routine, int op_index)
	{
#if PPC_A64_JIT
		ppc_jit_block blk;
		return ppc_jit_aarch64_compile(routine, (const uint8 *)Mac2HostAddr(RAMBase), RAMBase, RAMSize, &blk)
			&& blk.n_insns > op_index;
#else
		return false;
#endif
	}

	void flush()
	{
#if PPC_A64_JIT
		ppc_jit_a64_enabled = jit_avail;
#endif
		cpu->invalidate_cache();
	}

	// The state before a case
	void preset(const isa_row &r, const isa_shape &s, int cls, int k, isa_rng &g, isa_state &st, uint32 *bias)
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

		int vs[4];
		const int nvs = isa_vr_sources(r, s, vs);
		for (int i = 0; i < nvs; i++)
			isa_gen_vr(g, cls, st.vr[vs[i]]);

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

		// The long routine starts with or. r29,r29,r29: CR0 as it leaves it
		const int32 v = (int32)st.gpr[29];
		uint32 f = v < 0 ? 8 : v > 0 ? 4 : 2;
		if (st.xer & 0x80000000)
			f |= 1;
		st.cr = (st.cr & 0x0fffffff) | (f << 28);
	}

	void print_inputs(const char *pfx, const isa_row &r, const isa_shape &s, const isa_state &in, const uint32 *bias)
	{
		char name[ISA_NAME_SIZE], value[ISA_VALUE_SIZE];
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

	int coverage();
	int main(const char *mode_name);
};

// Every decode-table entry has a row or a reason; every row decodes to
// its entry
int isa_tester::coverage()
{
	typedef sheepshaver_cpu::instr_info_t info;
	const std::vector<info> &tab = cpu->decode_table();
	const int n_rows = ISA_N(isa_rows);
	int covered = 0, excluded = 0, pending = 0, bad = 0;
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
		} else if (ii.format == sheepshaver_cpu::VX_form || ii.format == sheepshaver_cpu::VXR_form
				   || ii.format == sheepshaver_cpu::VA_form) {
			bad++;
			fprintf(stderr, "ISA-TEST: no row for %s\n", ii.name);
		} else
			pending++;		// Phase (b): integer, FP, load and store, branch, CR, SPR
	}
	for (int j = 0; j < n_rows; j++) {
		const isa_row &r = isa_rows[j];
		int n;
		const isa_shape *shapes = isa_layout_shapes(r.layout, &n);
		const info *ii = cpu->decode_entry(isa_encode(r, shapes[0], 0));
		if (ii == NULL || strcmp(ii->name, r.name)) {
			bad++;
			fprintf(stderr, "ISA-TEST: row %s decodes as %s\n", isa_row_key(r).c_str(), ii ? ii->name : "nothing");
		}
	}
	fprintf(stderr, "ISA-TEST: coverage: %d of %d decode-table entries have rows (%d rows with the variants); "
			"%d excluded; %d not yet written (phase b: integer, FP, load and store, branch, CR, SPR)\n",
			covered, (int)tab.size(), n_rows, excluded, pending);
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

static std::string isa_line_text(const isa_line &l)
{
	char buf[40];
	snprintf(buf, sizeof(buf), "%d %08x%08x", l.ncases, (uint32)(l.digest >> 32), (uint32)l.digest);
	return buf;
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
	if (RAMSize < 0x400000) {
		fprintf(stderr, "ISA-TEST: needs 4 MB of RAM or more\n");
		return 2;
	}
	win = RAMBase + 0x204000 - ISA_WIN_SIZE / 2;
	code = RAMBase + 0x100000;

#if PPC_A64_JIT
	jit_avail = ppc_jit_a64_enabled;
#else
	jit_avail = false;
#endif
#if PPC_ENABLE_JIT
	// The interp legs must be the interpreter. The dyngen JIT has no
	// leg of its own yet.
	if (cpu->use_jit)
		fprintf(stderr, "ISA-TEST: the dyngen JIT is not tested; its legs are still to be written\n");
	cpu->use_jit = false;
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

	int errors = coverage();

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

		// The routines: [op, EXEC_RETURN] at +0, the long one at +0x20
		const int n_routines = n_shapes * n_imm;
		std::vector<uint32> ops(n_routines);
		std::vector<int> op_index(n_routines);
		for (int s = 0; s < n_shapes; s++) {
			for (int i = 0; i < n_imm; i++) {
				const int ix = s * n_imm + i;
				const uint32 slot = code + ix * 0x80;
				const uint32 op = isa_encode(r, shapes[s], i);
				ops[ix] = op;
				WriteMacInt32(slot, op);
				WriteMacInt32(slot + 4, POWERPC_EXEC_RETURN);
				uint32 p = slot + 0x20;
				#define ISA_EMIT(x) do { WriteMacInt32(p, (x)); p += 4; } while (0)
				#define ISA_OR(a) ((31u << 26) | ((a) << 21) | ((a) << 16) | ((a) << 11) | (444 << 1))
				#define ISA_VOR(v) (ISA_V(1156) | ((v) << 21) | ((v) << 16) | ((v) << 11))
				#define ISA_CROR(b) ((19u << 26) | ((b) << 21) | ((b) << 16) | ((b) << 11) | (449 << 1))
				ISA_EMIT(ISA_OR(29) | 1);			// or. r29,r29,r29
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
				op_index[ix] = (p - (slot + 0x20)) / 4;
				ISA_EMIT(op);
				const int d = isa_vr_dest(r, shapes[s]);
				if (d >= 0)
					ISA_EMIT(ISA_VOR(d));
				ISA_EMIT(ISA_CROR(2));
				ISA_EMIT(ISA_CROR(26));
				ISA_EMIT(POWERPC_EXEC_RETURN);
				#undef ISA_EMIT
				#undef ISA_OR
				#undef ISA_VOR
				#undef ISA_CROR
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
				for (int i = 0; i < n_imm; i++) {
					const int ix = s * n_imm + i;
					const uint32 alone = code + ix * 0x80, block = alone + 0x20;
					char seed[128];
					snprintf(seed, sizeof(seed), "%s %s %d", key.c_str(), shapes[s].name, i);
					isa_rng g;
					g.s = isa_fnv_str(seed);
					for (int k = 0; k < n_cases; k++) {
						static isa_state in, out[LEG_COUNT];
						uint32 bias[32];
						preset(r, shapes[s], c, k, g, in, bias);
						for (int l = 0; l < LEG_COUNT; l++) {
							if (!legs[l])
								continue;
							run(l, l == LEG_INTERP || l == LEG_JIT ? alone : block, in, out[l]);
							h[l] = isa_digest(h[l], out[l], bias);
							if (l != LEG_INTERP && memcmp(&out[l], &out[LEG_INTERP], sizeof(isa_state))) {
								const std::string dk = key + " " + isa_leg_names[l];
								if (l == LEG_INTERP_BLOCK)
									errors++;
								if (!detail_seen[dk] && details.size() < 64) {
									detail_seen[dk] = true;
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
									memcpy(dt.bias, bias, sizeof(bias));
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
							print_inputs("ISA-DUMP:  ", r, shapes[s], in, bias);
							for (int l = 0; l < LEG_COUNT; l++) {
								if (!legs[l])
									continue;
								std::string changes;
								for (int e = 0; e < ISA_EL_COUNT; e++) {
									isa_element(in, bias, e, name, va);
									isa_element(out[l], bias, e, name, vb);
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
#if PPC_A64_JIT
	ppc_jit_a64_enabled = jit_avail;
#endif
	fprintf(stderr, "ISA-TEST: %d rows, %d cases\n", rows_run, total_cases);
	for (int l = LEG_JIT; l <= LEG_JIT_BLOCK; l++) {
		if (!legs[l])
			continue;
		fprintf(stderr, "ISA-TEST: %s: of %d rows, the JIT compiled the op %s in %d, in some routines in %d, "
				"and left it to the interpreter in %d\n", isa_leg_names[l], rows_run,
				l == LEG_JIT ? "alone in its block" : "inside a longer block", jit_rows[l][0], jit_rows[l][1], jit_rows[l][2]);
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
		isa_print_diff("alone", dt.ref, "long", dt.got, dt.bias);
	}

	if (mode == DUMP)
		return errors ? 2 : 0;

	if (mode == RECORD) {
		if (errors) {
			fprintf(stderr, "ISA-TEST: %d faults in the test itself; nothing recorded\n", errors);
			return 2;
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
	std::vector<isa_exception> exc;
	if (exc_file && *exc_file)
		isa_read_exceptions(exc_file, exc);
	int fails = 0;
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
			const size_t sp = i->first.find(' ');
			const std::string row = i->first.substr(0, sp), cls = i->first.substr(sp + 1);
			const isa_exception *ex = NULL;
			for (size_t e = 0; e < exc.size() && !ex; e++)
				if (isa_glob_list(exc[e].row.c_str(), row.c_str()) && isa_glob_list(exc[e].cls.c_str(), cls.c_str())
					&& isa_glob_list(exc[e].engine.c_str(), eng.c_str())) {
					exc[e].used = true;
					ex = &exc[e];
				}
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
				print_inputs("ISA-TEST:      ", isa_rows[dt.row], shapes[dt.shape], dt.in, dt.bias);
				isa_print_diff("interp", dt.ref, isa_leg_names[l], dt.got, dt.bias);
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
			if (legs[l] && l != LEG_INTERP_BLOCK)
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

// Called from main(), before the ROM is loaded: SS_ISA_TEST is set
int isa_test_run(void)
{
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);
	ppc_cpu = new sheepshaver_cpu();
	isa_tester t(ppc_cpu);
	const int status = t.main(getenv("SS_ISA_TEST"));
	fflush(stdout);
	fflush(stderr);
	return status;
}
