/*
 *  isa_bench.inc - Speed of AltiVec and scalar floating point (tests/isa)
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
 *  Included by sheepshaver_glue.cpp. With SS_ISA_TEST=bench the emulator
 *  runs this before it loads the ROM (none is needed) and exits.
 *  tests/isa/run.sh bench sets it up.
 *
 *  Guest routines written here, each run on the interpreter and on the
 *  JIT, with VSCR[NJ] clear and set:
 *
 *    scalar  a Mandelbrot set, one point at a time: fmuls, fadds, fmadds
 *    vfrz    the same, four points at a time: vmaddfp, vaddfp, vsubfp and
 *            vcmpgtfp; an escaped point's z stays as it was (vsel), and
 *            each group runs every iteration
 *    vrec    as vfrz, but a group stops once all four have escaped
 *            (vcmpgtfp. and a branch on CR6), as programs do
 *    vnan    as vfrz, without vsel: escaped points go on to infinity and
 *            NaN, so the NaN results' path is timed
 *    op-*    one instruction, eight times in a bdnz loop (or eight of a
 *            few, such as op-lve-stve's element loads and stores and
 *            op-vshift's shifts and rotates); "-nan" forms have a NaN in
 *            one lane of a source. op-vest-mix puts vlogefp and
 *            vexptefp, which the JIT runs through a C call, among a
 *            vector load, inline vector FP and a GPR in use across them
 *
 *  Each line gives the counts' checksum (the same on every engine, and
 *  for scalar, vfrz and vrec), the final z's checksum, and with
 *  SS_BENCH_SECS > 0 the time: guest instructions a second, and for the
 *  Mandelbrot routines the useful floating-point operations a second (8
 *  for each point's iteration, counting a multiply-add as 2). On the
 *  AArch64 JIT a line also gives, for one run, the returns to the
 *  dispatcher ("exits") and those after which the interpreter ran the
 *  next block ("misses"), from ppc_jit_aarch64_lookups and _misses
 *  (left out in trees without them).
 *
 *  Environment:
 *    SS_BENCH_SECS   run each item for this long (default 0: once, for the
 *                    checksums only)
 *    SS_BENCH_ONLY   comma list of item names (default: all)
 *    SS_BENCH_NJ     0, 1 or both (default both)
 *    SS_BENCH_ENG    interp, jit or both (default both)
 *
 *  It uses only the CPU's registers and guest memory, so that it can be
 *  built into older trees too, for comparisons.
 */

#include <time.h>

namespace isa_bench_enc {
static inline uint32 eD(uint32 op, uint32 rt, uint32 ra, int32 imm) { return (op << 26) | (rt << 21) | (ra << 16) | ((uint32)imm & 0xffff); }
static inline uint32 eX31(uint32 rt, uint32 ra, uint32 rb, uint32 xo) { return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1); }
static inline uint32 eVX(uint32 vd, uint32 va, uint32 vb, uint32 xo) { return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo; }
// vD = vA * vC + vB for the multiply-adds; vsel: vC's bits pick vB over vA
static inline uint32 eVA(uint32 vd, uint32 va, uint32 vb, uint32 vc, uint32 xo) { return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo; }
// frD = frA * frC + frB
static inline uint32 eA59(uint32 d, uint32 a, uint32 b, uint32 c, uint32 xo) { return (59u << 26) | (d << 21) | (a << 16) | (b << 11) | (c << 6) | (xo << 1); }
static inline uint32 eBC(uint32 bo, uint32 bi, int32 disp) { return (16u << 26) | (bo << 21) | (bi << 16) | ((uint32)disp & 0xfffc); }
static inline uint32 eLVX(uint32 vd, uint32 rb) { return eX31(vd, 0, rb, 103); }
static inline uint32 eSTVX(uint32 vs, uint32 rb) { return eX31(vs, 0, rb, 231); }
static inline uint32 eMTCTR(uint32 rs) { return eX31(rs, 9, 0, 467); }
static inline uint32 eFCMPU(uint32 crf, uint32 a, uint32 b) { return (63u << 26) | (crf << 23) | (a << 16) | (b << 11); }
static inline uint32 eFMR(uint32 d, uint32 b) { return (63u << 26) | (d << 21) | (b << 11) | (72 << 1); }
enum {
	VADDFP = 10, VSUBFP = 74, VCMPGTFP = 710, VCMP_RC = 1024, VANDC = 1092, VOR = 1156,
	VXOR = 1220, VADDUWM = 128, VMRGHW = 140, VMADDFP = 46, VSEL = 42,
	VCFSX = 842, VCTSXS = 970, VCMPBFP = 966, VEXPTEFP = 394, VLOGEFP = 458,
	// opcode 31
	LVSL = 6, LVSR = 38, LVEBX = 7, LVEHX = 39, LVEWX = 71, STVEBX = 135, STVEHX = 167, STVEWX = 199,
	FADDS = 21, FSUBS = 20, FMULS = 25, FMADDS = 29,
	BO_TRUE = 12, BO_FALSE = 4, BO_DNZ = 16
};
}

class isa_bench_cpu : public sheepshaver_cpu {
	enum { W = 128, H = 96, N = W * H, MAXITER = 256 };
	enum { KIND_MANDEL, KIND_OP };
	struct item {
		const char *name;
		int kind;
		uint32 entry;
		// Mandelbrot: a point at a time or four; op: the instructions it
		// runs a loop for, and whether a source has a NaN lane
		bool scalar, nan_src, fp;
		// Instructions: before the loop, in it, after it; and whether
		// the loop stops at the exit test (5 instructions in)
		int setup, inner, tail;
		bool early;
	};
	uint32 code, cr_a, ci_a, cnt_a, z_a, buf_a;
	bool jit_avail;
	item items[48];
	int n_items;
	uint32 pc_;

	void emit(uint32 w) { WriteMacInt32(pc_, w); pc_ += 4; }

	static double now()
	{
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return ts.tv_sec + ts.tv_nsec * 1e-9;
	}

	static uint32 fnv(uint32 h, uint32 w)
	{
		for (int i = 0; i < 4; i++)
			h = (h ^ ((w >> (8 * i)) & 0xff)) * 0x01000193u;
		return h;
	}

	static uint32 f2u(float f) { uint32 u; memcpy(&u, &f, 4); return u; }

	// A Mandelbrot routine. r3 c's real parts, r4 their imaginary parts,
	// r5 the counts, r9 the final real parts of z, r6 the points, r7 the
	// iterations at most. v10 = 4.0, v11 = -0.0, v12 = 1 in each word;
	// f29 = 4.0, f30 = 0.0.
	void add_mandel(const char *name, bool scalar, bool rec, bool freeze)
	{
		using namespace isa_bench_enc;
		item &it = items[n_items++];
		pc_ = code + 0x1000 * n_items;
		it.name = name; it.kind = KIND_MANDEL; it.entry = pc_;
		it.scalar = scalar; it.nan_src = false; it.fp = scalar;
		it.early = scalar || rec;
		uint32 outer = pc_, loop, exit_br = 0;
		if (scalar) {
			emit(eD(48, 0, 3, 0));			// lfs f0,0(r3)
			emit(eD(48, 1, 4, 0));			// lfs f1,0(r4)
			emit(eFMR(2, 30));
			emit(eFMR(3, 30));
			emit(eD(14, 8, 0, 0));			// li r8,0
			emit(eMTCTR(7));
			it.setup = 6;
			loop = pc_;
			emit(eA59(5, 2, 0, 2, FMULS));	// zr^2
			emit(eA59(6, 3, 0, 3, FMULS));	// zi^2
			emit(eA59(7, 5, 6, 0, FADDS));	// |z|^2
			emit(eFCMPU(1, 7, 29));
			exit_br = pc_;
			emit(0);						// bgt cr1,out
			emit(eD(14, 8, 8, 1));			// addi r8,r8,1
			emit(eA59(9, 2, 2, 0, FADDS));	// 2 zr
			emit(eA59(3, 9, 1, 3, FMADDS));	// zi = 2 zr zi + ci
			emit(eA59(5, 5, 6, 0, FSUBS));
			emit(eA59(2, 5, 0, 0, FADDS));	// zr = zr^2 - zi^2 + cr
			emit(eBC(BO_DNZ, 0, loop - pc_));
			it.inner = 11;
			WriteMacInt32(exit_br, eBC(BO_TRUE, 5, pc_ - exit_br));
			emit(eD(36, 8, 5, 0));			// stw r8,0(r5)
			emit(eD(52, 2, 9, 0));			// stfs f2,0(r9)
			for (int r = 3; r <= 5; r++)
				emit(eD(14, r, r, 4));
			emit(eD(14, 9, 9, 4));
			emit(eD(13, 6, 6, -1));			// addic. r6,r6,-1
		} else {
			emit(eLVX(0, 3));
			emit(eLVX(1, 4));
			emit(eVX(2, 2, 2, VXOR));
			emit(eVX(3, 3, 3, VXOR));
			emit(eVX(4, 4, 4, VXOR));
			it.setup = 6;
			if (!freeze) {
				emit(eVX(13, 13, 13, VXOR));	// the points escaped so far
				it.setup++;
			}
			emit(eMTCTR(7));
			loop = pc_;
			emit(eVA(5, 2, 11, 2, VMADDFP));	// zr^2 (+ -0)
			emit(eVA(6, 3, 11, 3, VMADDFP));	// zi^2
			emit(eVX(7, 5, 6, VADDFP));		// |z|^2
			emit(eVX(8, 7, 10, VCMPGTFP | (rec ? VCMP_RC : 0)));	// escaped
			if (rec) {
				exit_br = pc_;
				emit(0);					// bt cr6[all],out
			}
			if (freeze)
				emit(eVX(9, 12, 8, VANDC));
			else {
				emit(eVX(13, 13, 8, VOR));
				emit(eVX(9, 12, 13, VANDC));
			}
			emit(eVX(4, 4, 9, VADDUWM));		// count the others
			emit(eVX(9, 2, 2, VADDFP));		// 2 zr
			if (freeze) {
				emit(eVA(9, 9, 1, 3, VMADDFP));	// 2 zr zi + ci
				emit(eVX(5, 5, 6, VSUBFP));
				emit(eVX(5, 5, 0, VADDFP));
				emit(eVA(2, 5, 2, 8, VSEL));		// escaped: z stays
				emit(eVA(3, 9, 3, 8, VSEL));
			} else {
				emit(eVA(3, 9, 1, 3, VMADDFP));
				emit(eVX(5, 5, 6, VSUBFP));
				emit(eVX(2, 5, 0, VADDFP));
			}
			emit(eBC(BO_DNZ, 0, loop - pc_));
			it.inner = (pc_ - loop) / 4;
			if (rec)
				WriteMacInt32(exit_br, eBC(BO_TRUE, 24, pc_ - exit_br));
			emit(eSTVX(4, 5));
			emit(eSTVX(2, 9));
			for (int r = 3; r <= 5; r++)
				emit(eD(14, r, r, 16));
			emit(eD(14, 9, 9, 16));
			emit(eD(13, 6, 6, -4));			// addic. r6,r6,-4
		}
		emit(eBC(BO_FALSE, 2, outer - pc_));	// bne outer
		emit(POWERPC_EXEC_RETURN);
		it.tail = 8;
	}

	// One instruction, eight times, in a bdnz loop of r7 iterations;
	// gen(i) gives the i-th
	template< class G >
	void add_op(const char *name, bool nan_src, bool fp, G gen)
	{
		using namespace isa_bench_enc;
		item &it = items[n_items++];
		pc_ = code + 0x1000 * n_items;
		it.name = name; it.kind = KIND_OP; it.entry = pc_;
		it.scalar = false; it.nan_src = nan_src; it.fp = fp; it.early = false;
		emit(eMTCTR(7));
		const uint32 loop = pc_;
		for (int i = 0; i < 8; i++)
			emit(gen(i));
		emit(eBC(BO_DNZ, 0, loop - pc_));
		emit(POWERPC_EXEC_RETURN);
		it.setup = 1; it.inner = 9; it.tail = 0;
	}

	struct g_vperm { uint32 operator()(int i) const { return isa_bench_enc::eVA(16 + i, 1, 2, 3, 43); } };
	struct g_vx { uint32 xo; uint32 operator()(int i) const { return isa_bench_enc::eVX(16 + i, 1, 2, xo); } };
	// Eight of a group, as g_vx
	struct g_vxs { const uint32 *xo; uint32 operator()(int i) const { return isa_bench_enc::eVX(16 + i, 1, 2, xo[i]); } };
	// Eight of a group of one-source forms (vB only)
	struct g_vx1s { const uint32 *xo; uint32 operator()(int i) const { return isa_bench_enc::eVX(16 + i, 0, 2, xo[i]); } };
	// vlogefp and vexptefp among a vector load, inline vector FP and a GPR
	// changed before the first and read after it
	struct g_vest_mix {
		uint32 operator()(int i) const
		{
			using namespace isa_bench_enc;
			switch (i) {
			case 0: return eLVX(16, 10);					// lvx v16,0,r10
			case 1: return eD(14, 12, 12, 1);				// addi r12,r12,1
			case 2: return eVX(17, 16, 2, VADDFP);
			case 3: return eVX(18, 0, 17, VLOGEFP);
			case 4: return eX31(19, 12, 10, LVSL);			// lvsl v19,r12,r10
			case 5: return eVA(20, 18, 1, 2, VMADDFP);		// v18 * v2 + v1
			case 6: return eVX(21, 0, 20, VEXPTEFP);
			default: return eD(14, 12, 12, -1);			// addi r12,r12,-1
			}
		}
	};
	struct g_va { uint32 xo; uint32 operator()(int i) const { return isa_bench_enc::eVA(16 + i, 1, 2, 3, xo); } };
	struct g_lvx { uint32 operator()(int i) const { return i & 1 ? isa_bench_enc::eSTVX(16 + i / 2, 11) : isa_bench_enc::eLVX(16 + i / 2, 10); } };
	// lvsl and lvsr, in turn, at an EA of 5 past a multiple of 16
	struct g_lvs { uint32 operator()(int i) const { return isa_bench_enc::eX31(16 + i, 12, 10, i & 1 ? isa_bench_enc::LVSR : isa_bench_enc::LVSL); } };
	// The element loads from r10 + 5, then the element stores to r11 + 5,
	// read back
	struct g_lve {
		uint32 operator()(int i) const
		{
			using namespace isa_bench_enc;
			static const uint32 xo[8] = { LVEBX, LVEHX, LVEWX, STVEWX, STVEHX, STVEBX, LVEWX, LVEHX };
			static const uint32 vr[8] = { 16, 17, 18, 16, 17, 18, 19, 20 };
			return eX31(vr[i], 12, i < 3 ? 10 : 11, xo[i]);
		}
	};
	struct g_fadds { uint32 operator()(int i) const { return isa_bench_enc::eA59(16 + i, 1, 2, 0, isa_bench_enc::FADDS); } };
	struct g_fmadds { uint32 operator()(int i) const { return isa_bench_enc::eA59(16 + i, 1, 2, 3, isa_bench_enc::FMADDS); } };

	void set_vr(int r, uint32 a, uint32 b, uint32 c, uint32 d)
	{
		vr(r).w[0] = a; vr(r).w[1] = b; vr(r).w[2] = c; vr(r).w[3] = d;
	}

	void set_jit(bool on)
	{
#if PPC_A64_JIT
		ppc_jit_a64_enabled = on && jit_avail;
#else
		(void)on;
#endif
	}

	// Run an item once: its guest instructions, and its checksums
	uint64 run_once(const item &it, uint32 &sum, uint32 &zsum, uint64 &point_its)
	{
		uint64 insns = 0;
		point_its = 0;
		fpscr() = 0;
		if (it.kind == KIND_MANDEL) {
			gpr(3) = cr_a; gpr(4) = ci_a; gpr(5) = cnt_a; gpr(9) = z_a;
			gpr(6) = N; gpr(7) = MAXITER;
			set_vr(10, f2u(4.0f), f2u(4.0f), f2u(4.0f), f2u(4.0f));
			set_vr(11, 0x80000000, 0x80000000, 0x80000000, 0x80000000);
			set_vr(12, 1, 1, 1, 1);
			fpr(29) = 4.0;
			fpr(30) = 0.0;
			execute(it.entry);
			sum = zsum = 0x811c9dc5u;
			const int step = it.scalar ? 1 : 4;
			for (int p = 0; p < N; p += step) {
				uint32 t = 0;
				for (int k = 0; k < step; k++) {
					const uint32 c = ReadMacInt32(cnt_a + 4 * (p + k));
					sum = fnv(sum, c);
					zsum = fnv(zsum, ReadMacInt32(z_a + 4 * (p + k)));
					point_its += c;
					if (c > t)
						t = c;
				}
				// The iterations run: all of them, or up to the exit
				// test that finds the point (or all four) escaped
				uint64 inner = (uint64)it.inner * MAXITER;
				if (it.early && t < MAXITER)
					inner = (uint64)it.inner * t + 5;
				insns += it.setup + inner + it.tail;
			}
		} else {
			const uint32 reps = 4096;
			gpr(7) = reps; gpr(10) = buf_a; gpr(11) = buf_a + 16; gpr(12) = 5;
			execute(it.entry);
			sum = zsum = 0x811c9dc5u;
			for (int r = 16; r < 24; r++)
				for (int k = 0; k < 4; k++)
					sum = fnv(sum, vr(r).w[k]);
			for (int r = 16; r < 24; r++)
				zsum = fnv(zsum, (uint32)fpr_dw(r)), zsum = fnv(zsum, (uint32)(fpr_dw(r) >> 32));
			insns = it.setup + (uint64)it.inner * reps;
		}
		return insns;
	}

public:
	int bench()
	{
		using namespace isa_bench_enc;
		if (RAMSize < 0x400000) {
			fprintf(stderr, "ISA-BENCH: needs 4 MB of RAM or more\n");
			return 2;
		}
#if PPC_A64_JIT
		jit_avail = ppc_jit_a64_enabled;
#else
		jit_avail = false;
#endif
		code = RAMBase + 0x100000;
		cr_a = RAMBase + 0x200000;
		ci_a = cr_a + 4 * N;
		cnt_a = ci_a + 4 * N;
		z_a = cnt_a + 4 * N;
		buf_a = z_a + 4 * N;
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				const float cr = (float)(-2.0 + 2.6 * (x + 0.5) / W);
				const float ci = (float)(-1.2 + 2.4 * (y + 0.5) / H);
				WriteMacInt32(cr_a + 4 * (y * W + x), f2u(cr));
				WriteMacInt32(ci_a + 4 * (y * W + x), f2u(ci));
			}
		for (int k = 0; k < 8; k++)
			WriteMacInt32(buf_a + 4 * k, 0x3f800000 + k);

		n_items = 0;
		add_mandel("scalar", true, false, true);
		add_mandel("vfrz", false, false, true);
		add_mandel("vrec", false, true, true);
		add_mandel("vnan", false, false, false);
		g_vx vaddfp = { VADDFP }, vcmp = { VCMPGTFP }, vcmpr = { VCMPGTFP | VCMP_RC };
		g_vx vadduwm = { VADDUWM }, vmrghw = { VMRGHW };
		g_vx vcfsx = { VCFSX }, vctsxs = { VCTSXS }, vcmpbfp = { VCMPBFP };
		g_va vmaddfp = { VMADDFP };
		add_op("op-vaddfp", false, false, vaddfp);
		add_op("op-vaddfp-nan", true, false, vaddfp);
		add_op("op-vmaddfp", false, false, vmaddfp);
		add_op("op-vmaddfp-nan", true, false, vmaddfp);
		// The multiply-sums: vA and vB's elements, summed into vC
		g_va vmsumubm = { 36 }, vmsummbm = { 37 }, vmsumuhm = { 38 }, vmsumuhs = { 39 };
		g_va vmsumshm = { 40 }, vmsumshs = { 41 };
		add_op("op-vmsumubm", false, false, vmsumubm);
		add_op("op-vmsummbm", false, false, vmsummbm);
		add_op("op-vmsumuhm", false, false, vmsumuhm);
		add_op("op-vmsumuhs", false, false, vmsumuhs);
		add_op("op-vmsumshm", false, false, vmsumshm);
		add_op("op-vmsumshs", false, false, vmsumshs);
		add_op("op-vcmpgtfp", false, false, vcmp);
		add_op("op-vcmpgtfp.", false, false, vcmpr);
		add_op("op-vadduwm", false, false, vadduwm);
		add_op("op-vmrghw", false, false, vmrghw);
		add_op("op-lvx-stvx", false, false, g_lvx());
		add_op("op-fadds", false, true, g_fadds());
		add_op("op-fmadds", false, true, g_fmadds());
		// Added later: after the others, whose sums take the VRs they leave
		add_op("op-vcfsx", false, false, vcfsx);
		add_op("op-vctsxs", false, false, vctsxs);
		add_op("op-vcmpbfp", false, false, vcmpbfp);
		// vsubfp, vmaxfp, vminfp, vrfin and vrfiz: the lane-wise FP helpers
		g_vx vsubfp = { 74 }, vmaxfp = { 1034 }, vminfp = { 1098 };
		g_vx vrfin = { 522 }, vrfiz = { 586 };
		add_op("op-vsubfp", false, false, vsubfp);
		add_op("op-vsubfp-nan", true, false, vsubfp);
		add_op("op-vmaxfp", false, false, vmaxfp);
		add_op("op-vminfp", false, false, vminfp);
		add_op("op-vrfin", false, false, vrfin);
		add_op("op-vrfiz", false, false, vrfiz);
		add_op("op-lvsl-lvsr", false, false, g_lvs());
		add_op("op-lve-stve", false, false, g_lve());
		// vslw, vsrw, vsraw, vrlw, vslh, vsrab, vsl, vslo
		static const uint32 vshift_xo[8] = { 388, 644, 900, 132, 324, 772, 452, 1036 };
		g_vxs vshift = { vshift_xo };
		add_op("op-vshift", false, false, vshift);
		// vaddubs, vaddshs, vadduws, vsubsws, vsububs, vaddsbs, vsubuhs, vaddsws
		static const uint32 vsat_xo[8] = { 512, 832, 640, 1920, 1536, 768, 1600, 896 };
		g_vxs vsat = { vsat_xo };
		add_op("op-vsat", false, false, vsat);
		// vpkuhum, vpkshss, vpkswus, vpkuwus, vupkhsb, vupklsh, vpkpx, vupkhpx
		static const uint32 vpack_xo[8] = { 14, 398, 334, 206, 526, 718, 782, 846 };
		g_vxs vpack = { vpack_xo };
		add_op("op-vpack", false, false, vpack);
		// The eight packs alone (no unpacks or vpkpx): vpkuhum, vpkuhus, vpkshss,
		// vpkshus, vpkuwum, vpkuwus, vpkswss, vpkswus
		static const uint32 vpack_mod_xo[8] = { 14, 142, 398, 270, 78, 206, 462, 334 };
		g_vxs vpack_mod = { vpack_mod_xo };
		add_op("op-vpack-mod", false, false, vpack_mod);
		// vrefp, vrsqrtefp, vexptefp, vlogefp, vrfin, vrfiz, vrfip, vrfim
		static const uint32 vest_xo[8] = { 266, 330, 394, 458, 522, 586, 650, 714 };
		g_vx1s vest = { vest_xo };
		add_op("op-vest", false, false, vest);
		add_op("op-vest-mix", false, false, g_vest_mix());
		// vperm v16..v23 = v1, v2, control v3 (VA form, xo 43)
		add_op("op-vperm", false, false, g_vperm());

		const char *secs_env = getenv("SS_BENCH_SECS");
		const double secs = secs_env && *secs_env ? atof(secs_env) : 0;
		const char *only = getenv("SS_BENCH_ONLY");
		const char *nj_env = getenv("SS_BENCH_NJ");
		const char *eng_env = getenv("SS_BENCH_ENG");
		const bool nj_both = !nj_env || !*nj_env || strcmp(nj_env, "both") == 0;
		const int nj_only = nj_both ? -1 : atoi(nj_env);
		const bool do_interp = !eng_env || !*eng_env || strcmp(eng_env, "jit") != 0;
		const bool do_jit = jit_avail && (!eng_env || !*eng_env || strcmp(eng_env, "interp") != 0);
		printf("ISA-BENCH: %dx%d points, %d iterations at most; JIT %s; %s\n", W, H, MAXITER,
			   jit_avail ? "on" : "off", secs > 0 ? "timed" : "checksums only");

		int status = 0;
		for (int i = 0; i < n_items; i++) {
			const item &it = items[i];
			if (only && *only) {
				// A comma list of names
				const size_t len = strlen(it.name);
				bool found = false;
				for (const char *p = only; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : NULL)
					if (strncmp(p, it.name, len) == 0 && (p[len] == ',' || p[len] == 0))
						found = true;
				if (!found)
					continue;
			}
			uint32 ref_sum = 0;
			bool have_ref = false;
			for (int nj = 0; nj < 2; nj++) {
				if (nj_only >= 0 && nj != nj_only)
					continue;
				if (it.fp && nj)		// VSCR[NJ] does not apply
					continue;
				for (int e = 0; e < 2; e++) {
					if ((e == 0 && !do_interp) || (e == 1 && !do_jit))
						continue;
					set_jit(e == 1);
					// The sources: v1, v2, v3 (and f1, f2, f3)
					set_vr(1, f2u(1.5f), f2u(-2.25f), it.nan_src ? 0x7fc00011 : f2u(3.0f), f2u(0.5f));
					set_vr(2, f2u(0.75f), f2u(1.25f), f2u(-1.0f), f2u(2.0f));
					set_vr(3, f2u(2.0f), f2u(0.5f), f2u(1.0f), f2u(-3.0f));
					fpr(1) = 1.5; fpr(2) = 0.75; fpr(3) = 2.0;
					vscr().set(nj ? 0x00010000 : 0);
					uint32 sum, zsum;
					uint64 pits;
					// Once to compile and check; then once more to count
					// the returns to the dispatcher (exits) and those
					// that found no code (misses), then for the time asked
					uint64 insns = run_once(it, sum, zsum, pits);
					char exits[64] = "";
#if PPC_A64_JIT && defined(PPC_JIT_AARCH64_LOOKUPS)
					if (e == 1) {
						const uint64 l0 = ppc_jit_aarch64_lookups, m0 = ppc_jit_aarch64_misses;
						uint32 s2, z2;
						uint64 p2;
						run_once(it, s2, z2, p2);
						snprintf(exits, sizeof exits, " exits %llu misses %llu",
								 (unsigned long long)(ppc_jit_aarch64_lookups - l0),
								 (unsigned long long)(ppc_jit_aarch64_misses - m0));
					}
#endif
					uint64 total_insns = 0, total_pits = 0;
					int runs = 0;
					double t0 = now(), t1 = t0;
					if (secs > 0) {
						do {
							uint32 s2, z2;
							uint64 p2;
							total_insns += run_once(it, s2, z2, p2);
							total_pits += p2;
							runs++;
							if (s2 != sum || z2 != zsum) {
								fprintf(stderr, "ISA-BENCH: %s changed its results between runs\n", it.name);
								status = 1;
							}
							t1 = now();
						} while (t1 - t0 < secs);
					}
					char rate[160] = "";
					if (runs) {
						const double dt = t1 - t0;
						int n = snprintf(rate, sizeof rate, " runs %d secs %.3f Minsn/s %.1f", runs, dt, total_insns / dt / 1e6);
						if (it.kind == KIND_MANDEL)
							snprintf(rate + n, sizeof rate - n, " MFLOPS %.1f", total_pits * 8.0 / dt / 1e6);
						else
							snprintf(rate + n, sizeof rate - n, " ns/op %.2f", dt * 1e9 / (runs * (double)(insns - it.setup) * 8 / 9));
					}
					printf("ISA-BENCH: %-15s %-6s nj %d  sum %08x z %08x insns %llu%s%s\n", it.name,
						   e ? "jit" : "interp", nj, sum, zsum, (unsigned long long)insns, exits, rate);
					fflush(stdout);
					// The counts are the same on every engine
					if (it.kind == KIND_MANDEL) {
						if (have_ref && sum != ref_sum) {
							fprintf(stderr, "ISA-BENCH: %s: counts differ from the first run's\n", it.name);
							status = 1;
						}
						ref_sum = sum;
						have_ref = true;
					}
				}
			}
		}
		set_jit(true);
		return status;
	}
};

// SS_ISA_TEST=bench
int isa_bench_run(void)
{
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);
	PVR = 0x000c0000;		// A 7400
	isa_bench_cpu *cpu = new isa_bench_cpu();
	ppc_cpu = cpu;
	const int status = cpu->bench();
	fflush(stdout);
	fflush(stderr);
	return status;
}
