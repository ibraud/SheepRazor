/*
 *  a64-jit-vec.cpp — the AArch64 JIT: AltiVec through NEON
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifdef __aarch64__

#include "a64-jit-internal.h"

static void emit_vfp_flags_save(void) {
	if (jit_vfp_saved)
		return;
	emit32(0xD53B4420 | RVFPSR);	/* MRS X9,FPSR */
	jit_vfp_saved = true;
}

static void emit_add_w_imm(int rd, int rn, uint32_t imm) {
	emit32(0x11000000 | ((imm & 0xFFF) << 10) | (rn << 5) | rd); /* ADD Wd,Wn,#imm */
}

static void patch_cbz_to_here(uint32_t *loc, uint32_t insn) {	/* CBZ/CBNZ, imm19 */
	int32_t off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)loc) >> 2;
	*loc = insn | (((uint32_t)off & 0x7FFFF) << 5);
}
static void patch_tbz_to_here(uint32_t *loc, uint32_t insn) {	/* TBZ/TBNZ, imm14 */
	int32_t off = (int32_t)((uint8_t *)jit_code_ptr - (uint8_t *)loc) >> 2;
	*loc = insn | (((uint32_t)off & 0x3FFF) << 5);
}

/* Store ARM64 Q register into VR[n] */
static void emit_store_vr(int qs, int vr_num) {
	uint32_t off = PPCR_VR(vr_num);
	jit_vr_flushed &= ~(1u << vr_num);
	emit32(0x3D800000 | ((off / 16) << 10) | (RSTATE << 5) | qs);
}

/* lvx, lvxl, stvx and stvxl: EA is (rA|0) + rB with the low four bits
 * cleared (AltiVec PEM, the lvx and stvx pages of chapter 6), so the 16
 * bytes stay within one page and one 128-byte line. Inline where lwz is
 * (the regions mapped one to one), else the C helper, which also reaches
 * memory mapped since and otherwise leaves vD alone or drops the store, as
 * the scalar forms do. A VR in regs is four host-endian words, so the bytes
 * are swapped within each word (REV32). Clobbers x0-x4, x16 and v0. */
static void emit_vec_ldst(uint32_t op, bool store) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vr = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit32(0x121C6C00 | (RTMP0 << 5) | RTMP0);                    /* AND W0,W0,#0xFFFFFFF0 */
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(RTMP0, 16, !store, store, valid_locs, &valid_count);
	uint32_t *slow = jit_code_ptr;
	a64_mov_reg(RTMP1, RTMP0);                                    /* x1 = EA */
	a64_mov_reg(RTMP0, RSTATE);                                   /* x0 = regs */
	emit_load_imm32(RTMP2, (int32_t)vr);                          /* x2 = VR */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)(store ? (void *)sheepshaver_jit_vec_store : (void *)sheepshaver_jit_vec_load));
	emit_blr(RTMP4);                            /* BLR x4 */
	uint32_t *done = jit_code_ptr; emit32(0);                     /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	if (store) {
		emit_code_line_check(RTMP0, slow, 0);
		emit_load_vr(0, vr);
		emit32(0x6E200800);                                       /* REV32 V0.16B,V0.16B */
		emit_membase();
		emit32(jit_membase ? 0x3CA04800 | (RTMP0 << 16) | (RMEMBASE << 5) : 0x3D800000 | (RTMP0 << 5)); /* STR Q0,[X16,W0,UXTW] */
	} else {
		emit_membase();
		emit32(jit_membase ? 0x3CE04800 | (RTMP0 << 16) | (RMEMBASE << 5) : 0x3DC00000 | (RTMP0 << 5)); /* LDR Q0,[X16,W0,UXTW] */
		emit32(0x6E200800);                                       /* REV32 V0.16B,V0.16B */
		emit_store_vr(0, vr);
	}
	patch_bcond(done, 14, jit_code_ptr);
}

static_assert(offsetof(powerpc_registers, vr) + 32 * 16 <= 4096, "VR elements in ADD #imm12 range");

/* lvebx, lvehx and lvewx, and stvebx, stvehx and stvewx: one element of
 * size bytes, at EA = (rA|0) + rB with its low bits cleared to the
 * element's size; the element is the one at EA's offset within its 16
 * bytes (AltiVec PEM, the lvebx, lvehx and lvewx pages, 6-14 to 6-17, and
 * stvebx, stvehx and stvewx, 6-25 to 6-27). The other elements of vD are
 * left as they were, as the interpreter does; the manual leaves them
 * undefined. A VR in regs is four host-endian words, so the element at
 * byte offset e of the 16 lies at e ^ 3 for a byte, e ^ 2 for a halfword
 * and e for a word. Inline where lwz is, else the C helper, as lvx.
 * Clobbers x0-x4 and x16. */
static void emit_vec_elem_ldst(uint32_t op, uint32_t size, bool store) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vr = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	if (size == 2)
		emit32(0x121F7800 | (RTMP0 << 5) | RTMP0);                /* AND W0,W0,#0xFFFFFFFE */
	else if (size == 4)
		emit32(0x121E7400 | (RTMP0 << 5) | RTMP0);                /* AND W0,W0,#0xFFFFFFFC */
	uint32_t *valid_locs[12] = {0};
	int valid_count = 0;
	emit_direct_access_valid_check(RTMP0, size, !store, store, valid_locs, &valid_count);
	uint32_t *slow = jit_code_ptr;
	a64_mov_reg(RTMP1, RTMP0);                                    /* x1 = EA */
	a64_mov_reg(RTMP0, RSTATE);                                   /* x0 = regs */
	emit_load_imm32(RTMP2, (int32_t)vr);                          /* x2 = VR */
	emit_load_imm32(RTMP3, (int32_t)size);                        /* x3 = size */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)(store ? (void *)sheepshaver_jit_vec_elem_store : (void *)sheepshaver_jit_vec_elem_load));
	emit_blr(RTMP4);                            /* BLR x4 */
	uint32_t *done = jit_code_ptr; emit32(0);                     /* B done */
	for (int i = 0; i < valid_count; i++)
		patch_cond_to_here(valid_locs[i], 3);
	if (store)
		emit_code_line_check(RTMP0, slow, 0);
	/* x2 = the element's offset in regs */
	emit32(0x12000C00 | (RTMP0 << 5) | RTMP2);                    /* AND W2,W0,#15 */
	if (size == 1)
		emit32(0x52000400 | (RTMP2 << 5) | RTMP2);                /* EOR W2,W2,#3 */
	else if (size == 2)
		emit32(0x521F0000 | (RTMP2 << 5) | RTMP2);                /* EOR W2,W2,#2 */
	emit_add_w_imm(RTMP2, RTMP2, PPCR_VR(vr));
	/* STRB/STRH/STR W1,[X20,X2]; with bit 22, the load */
	const uint32_t regs_str = (size == 1 ? 0x38206800 : size == 2 ? 0x78206800 : 0xB8206800) | (RTMP2 << 16) | (RSTATE << 5) | RTMP1;
	const uint32_t rev = size == 2 ? 0x5AC00400 | (RTMP1 << 5) | RTMP1 /* REV16 W1,W1 */
	                   : size == 4 ? 0x5AC00800 | (RTMP1 << 5) | RTMP1 /* REV W1,W1 */ : 0;
	emit_membase();
	if (store) {
		emit32(regs_str | 0x00400000);                            /* LDR* W1,[X20,X2] */
		if (rev) emit32(rev);
		emit_guest_str(size, RTMP0, RTMP1);
	} else {
		emit_guest_ldr(size, RTMP0, RTMP1);
		if (rev) emit32(rev);
		emit32(regs_str);
	}
	patch_bcond(done, 14, jit_code_ptr);
	if (!store)
		jit_vr_flushed &= ~(1u << vr);
}

/* Each byte lane L of vq gets the number of the byte element it holds in
 * regs, L ^ 3: from the first, 3, 2, 1, 0, 7, 6, 5, 4, then those 8 more.
 * Clobbers x1 and x2. */
static void emit_byte_lanes(int q) {
	emit_load_imm64(RTMP1, 0x0405060700010203ULL);
	emit32(0xB205C000 | (RTMP1 << 5) | RTMP2);                    /* ORR X2,X1,#0x0808080808080808 */
	emit32(0x9E670000 | (RTMP1 << 5) | q);                        /* FMOV Dq,X1 */
	emit32(0x4E181C00 | (RTMP2 << 5) | q);                        /* INS Vq.D[1],X2 */
}

/* lvsl and lvsr: byte element i of vD is sh + i, where sh is EA & 15 for
 * lvsl and 16 - (EA & 15) for lvsr, EA = (rA|0) + rB (AltiVec PEM, 6-18
 * and 6-20); nothing is read. In regs byte element i lies at i ^ 3, so
 * lane L gets (L ^ 3) + sh. Clobbers x0-x2, v0 and v1. */
static void emit_vec_lvs(uint32_t op, bool left) {
	const uint32_t ra = PPC_RA(op), rb = PPC_RB(op), vd = PPC_RD(op);
	emit_load_gpr(RTMP0, ra == 0 ? rb : ra);
	if (ra != 0) { emit_load_gpr(RTMP1, rb); emit32(0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
	emit32(0x12000C00 | (RTMP0 << 5) | RTMP0);                    /* AND W0,W0,#15 */
	if (!left) {
		emit_load_imm32(RTMP1, 16);
		emit32(0x4B000000 | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* SUB W0,W1,W0 */
	}
	emit_byte_lanes(0);
	emit32(0x4E010C00 | (RTMP0 << 5) | 1);                        /* DUP V1.16B,W0 */
	emit32(0x4E218400);                                           /* ADD V0.16B,V0.16B,V1.16B */
	emit_store_vr(0, vd);
}

/* AltiVec field extraction */
static inline uint32_t VR_VD(uint32_t op) { return (op >> 21) & 0x1F; }
static inline uint32_t VR_VA(uint32_t op) { return (op >> 16) & 0x1F; }
static inline uint32_t VR_VB(uint32_t op) { return (op >> 11) & 0x1F; }
static inline uint32_t VR_VC(uint32_t op) { return (op >> 6) & 0x1F; }

/* AltiVec floating point (AltiVec PEM, chapter 3.2; see ppc-altivec-fp.hpp).
 * With VSCR[NJ] set, a denormal source or result counts as a zero of the
 * same sign. A NaN result follows the AltiVec rules (the first NaN source,
 * quieted, or the default NaN), which NEON does not. So the native op runs
 * on sources flushed when NJ is set; when a lane of the result is a NaN,
 * an out-of-line fix-up after the block's exit (emit_vfp_nan_fixup) puts
 * the AltiVec NaN in that lane, from the sources, which are still those of
 * the instruction since vD is not yet stored. W0 holds VSCR throughout,
 * when something is to be flushed; v28 to v31 are scratch. */
#define VSCR_NJ_BIT 16
static void emit_vfp_load_vscr(void) {
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
}
/* When NJ is set, each lane of the registers in mask (bit n for vn) that
 * is a zero or a denormal becomes a zero of its sign: one whose magnitude
 * is below the smallest normal, 0x00800000. A NaN compares false and stays. */
static void emit_vfp_flush(uint32_t mask) {
	if (!mask)
		return;
	uint32_t *skip = jit_code_ptr; emit32(0);
	emit32(0x4F04441E);	/* MOVI v30.4s, #0x80, LSL #16 */
	for (uint32_t n = 0; n < 4; n++) {
		if (!(mask & (1u << n))) continue;
		emit32(0x6EA0EC00 | (n << 16) | (30 << 5) | 31);	/* FACGT v31.4s, v30.4s, vn.4s */
		emit32(0x6F3F07FF);					/* USHR v31.4s, v31.4s, #1 */
		emit32(0x4E601C00 | (31 << 16) | (n << 5) | n);	/* BIC vn.16b, vn.16b, v31.16b */
	}
	patch_tbz_to_here(skip, 0x36000000 | (VSCR_NJ_BIT << 19) | RTMP0);	/* TBZ w0, #NJ */
}
/* Bit q, for host register vq, when VR vr may hold a denormal */
static uint32_t vfp_to_flush(uint32_t vr, uint32_t q) {
	return (jit_vr_flushed >> vr) & 1 ? 0 : 1u << q;
}
/* Room for one more NaN fix-up in the block */
static bool jit_nan_fixup_room(void) {
	return jit_n_nan_fixups < (int)(sizeof(jit_nan_fixups) / sizeof(jit_nan_fixups[0]));
}
/* Stores the result in vr into vD. A lane of it that is a NaN goes first
 * through the fix-up, which returns here. src: vA, vB and vC, in the
 * order of precedence of their NaNs, nsrc of them. flush_out: flush the
 * result when NJ is set. The caller has checked jit_nan_fixup_room. */
static void emit_vfp_store(uint32_t vr, uint32_t vd, bool flush_out, const uint32_t *src, int nsrc) {
	emit32(0x6EB0F800 | (vr << 5) | 31);	/* FMINV s31, vr.4s: a NaN if any lane is */
	emit32(0x1E3F23E0);						/* FCMP s31, s31 */
	const int n = jit_n_nan_fixups++;
	jit_nan_fixups[n].branch = jit_code_ptr; emit32(0);	/* B.VS fix-up */
	jit_nan_fixups[n].back = jit_code_ptr;
	for (int k = 0; k < 3; k++)
		jit_nan_fixups[n].reg[k] = k < nsrc ? (uint8_t)src[k] : 0;
	jit_nan_fixups[n].single = false;
	jit_nan_fixups[n].vsrc = (uint8_t)nsrc;
	jit_nan_fixups[n].vres = (uint8_t)vr;
	if (flush_out)
		emit_vfp_flush(1u << vr);
	emit_store_vr(vr, vd);
	jit_vr_flushed |= 1u << vd;
}

/* The vector FP instructions that compiled code leaves to the
 * interpreter's model (ppc-altivec-fp.hpp), lane by lane, as the
 * interpreter runs it: the same flush, NaNs and host rounding. */
static void jit_vfp_model(powerpc_registers *r, uint32_t op)
{
	/* The vector instructions change no FPSCR bit: the host flags that the
	 * model raises go, those raised before stay (as execute_vector_fp) */
	const int before = fetestexcept(FE_ALL_EXCEPT);
	altivec_fp::compute(altivec_fp::kind_of(op), r->vr[VR_VA(op)].w, r->vr[VR_VB(op)].w,
						r->vr[VR_VC(op)].w, r->vr[VR_VD(op)].w, r->vscr.get_nj() != 0);
	__asm__ __volatile__ ("");
	const int raised = fetestexcept(FE_ALL_EXCEPT) & ~before;
	if (raised)
		feclearexcept(raised);
}
/* The call, for an instruction writing VR vd. It reads and writes only
 * the VRs and VSCR in regs; x19 to x28, with the cached GPRs, survive it.
 * Under NJ the model leaves no denormal in vD. */
static void emit_vfp_model_call(uint32_t op, uint32_t vd) {
	a64_mov_reg(RTMP0, RSTATE);					/* x0 = regs */
	emit_load_imm32(RTMP1, (int32_t)op);			/* w1 = the instruction */
	emit_load_imm64(RTMP4, (uint64_t)(uintptr_t)jit_vfp_model);
	emit_blr(RTMP4);			/* BLR x4 */
	jit_vr_flushed |= 1u << vd;
}

/* Before an instruction at pc that rounds, once its checks have passed.
 * It uses W0 and X1. */
static void emit_vfp_rn_test(uint32_t pc) {
	if (jit_rn_tested)
		return;
	jit_rn_tested = true;
	/* As isync's return: the block's lazy state, here on both paths */
	jit_fp_record_barrier();
	lazy_flush_cr0();
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_FPSCR);
	emit32(0x7200041F | (RTMP0 << 5));			/* TST w0, #3: FPSCR[RN] */
	uint32_t *nearest = jit_code_ptr;
	emit32(0);									/* B.EQ nearest */
	ra_flush_all();
	emit_load_imm32(RTMP0, (int32_t)pc);
	a64_str_w_imm(RTMP0, RSTATE, PPCR_PC);
	emit_load_imm64(RTMP1, (uint64_t)(uintptr_t)&jit_rn_interp_pc);
	a64_str_w_imm(RTMP0, RTMP1, 0);
	/* Never chained: a block starting at pc would come back here */
	jit_exit_tag = JIT_EXIT_RN;
	emit_return_to_dispatch();
	patch_cond_to_here(nearest, 0x0);			/* EQ */
}

/* The record forms of the vector compares (Rc, 0x400 in the extended
 * opcode) set CR6 from the result in vq, whose lanes are all ones or all
 * zeros: 8 when every lane is true, 2 when none is, 0 otherwise (AltiVec
 * PEM, 2.4.1, Table 2-3, p. 2-7). vcmpbfp. sets only the 2, when every
 * lane is zero (ones false). Uses w1 to w3. */
static void emit_vcmp_cr6(int q, bool ones) {
	emit32(0x4E083C00 | (q << 5) | RTMP1);	/* UMOV x1, vq.d[0] */
	emit32(0x4E183C00 | (q << 5) | RTMP2);	/* UMOV x2, vq.d[1] */
	if (ones) emit32(0x8A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP3);	/* AND x3, x1, x2 */
	emit32(0xAA000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);	/* ORR x1, x1, x2 */
	if (ones) {
		emit32(0xB100047F | (RTMP3 << 5));	/* CMN x3, #1: all ones */
		emit32(0x1A9F17E0 | RTMP3);			/* CSET w3, EQ */
	}
	emit32(0xF100001F | (RTMP1 << 5));		/* CMP x1, #0: all zeros */
	emit32(0x1A9F17E0 | RTMP1);				/* CSET w1, EQ */
	if (ones) {
		emit32(0x0B000800 | (RTMP3 << 16) | (RTMP1 << 5) | RTMP3);	/* ADD w3, w1, w3, LSL #2 */
		emit32(0x531F7800 | (RTMP3 << 5) | RTMP3);	/* LSL w3, w3, #1 */
	} else
		emit32(0x531F7800 | (RTMP1 << 5) | RTMP3);	/* LSL w3, w1, #1 */
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_CR);
	emit32(0x331C0C00 | (RTMP3 << 5) | RTMP2);	/* BFI w2, w3, #4, #4 */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_CR);
}

/* Sets VSCR[SAT] when a lane of vq is not zero, and otherwise leaves it
 * (AltiVec PEM, 2.3.2, p. 2-6: only an instruction that saturates sets it;
 * none clears it). Clobbers vq, w1 and w2. */
static void emit_vsat(int q) {
	emit32(0x6EB0A800 | (q << 5) | q);					/* UMAXV sq, vq.4s */
	emit32(0x1E260000 | (q << 5) | RTMP1);				/* FMOV w1, sq */
	uint32_t *skip = jit_code_ptr; emit32(0);
	a64_ldr_w_imm(RTMP2, RSTATE, PPCR_OFF(vscr));
	emit32(0x32000000 | (RTMP2 << 5) | RTMP2);			/* ORR w2, w2, #1: SAT */
	a64_str_w_imm(RTMP2, RSTATE, PPCR_OFF(vscr));
	patch_cbz_to_here(skip, 0x34000000 | RTMP1);		/* CBZ w1 */
}

/* ---- AltiVec ---- */

/* The AltiVec operations that are one NEON instruction of vA and vB */
struct jit_vx_binary_op { uint16_t code; uint32_t neon; };
static const struct jit_vx_binary_op jit_vx_binary[] = {
	{ 0, 0x4E208400 },	/* vaddubm */
	{ 64, 0x4E608400 },	/* vadduhm */
	{ 128, 0x4EA08400 },	/* vadduwm */
	{ 1024, 0x6E208400 },	/* vsububm */
	{ 1088, 0x6E608400 },	/* vsubuhm */
	{ 1152, 0x6EA08400 },	/* vsubuwm */
	{ 1028, 0x4E201C00 },	/* vand */
	{ 1092, 0x4E601C00 },	/* vandc */
	{ 1156, 0x4EA01C00 },	/* vor */
	{ 1220, 0x6E201C00 },	/* vxor */
	{ 258, 0x4E206400 },	/* vmaxsb: SMAX.16B */
	{ 322, 0x4E606400 },	/* vmaxsh: SMAX.8H */
	{ 386, 0x4EA06400 },	/* vmaxsw: SMAX.4S */
	{ 2, 0x6E206400 },	/* vmaxub: UMAX.16B */
	{ 66, 0x6E606400 },	/* vmaxuh: UMAX.8H */
	{ 130, 0x6EA06400 },	/* vmaxuw: UMAX.4S */
	{ 770, 0x4E206C00 },	/* vminsb: SMIN.16B */
	{ 834, 0x4E606C00 },	/* vminsh: SMIN.8H */
	{ 898, 0x4EA06C00 },	/* vminsw: SMIN.4S */
	{ 514, 0x6E206C00 },	/* vminub: UMIN.16B */
	{ 578, 0x6E606C00 },	/* vminuh: UMIN.8H */
	{ 642, 0x6EA06C00 },	/* vminuw: UMIN.4S */
};

bool jit_op_vx_binary(uint32_t op, uint32_t pc) {
	(void)pc;
	const uint32_t vxo = op & 0x7FF;
	for (size_t i = 0; i < sizeof(jit_vx_binary) / sizeof(jit_vx_binary[0]); i++) {
		if (jit_vx_binary[i].code != vxo)
			continue;
		emit_load_vr(0, VR_VA(op)); emit_load_vr(1, VR_VB(op));
		emit32(jit_vx_binary[i].neon|(1<<16)|(0<<5)|0);
		emit_store_vr(0, VR_VD(op));
		return true;
	}
	return false;
}

/* 31.103 lvx vD,rA,rB
 * 31.359 lvxl: as lvx; the LRU hint means nothing here */
bool jit_op_lvx(uint32_t op, uint32_t pc) {
	emit_vec_ldst(op, false);
	return true;
}

/* 31.231 stvx vS,rA,rB
 * 31.487 stvxl */
bool jit_op_stvx(uint32_t op, uint32_t pc) {
	emit_vec_ldst(op, true);
	return true;
}

/* 31.7 lvebx vD,rA,rB
 * 31.39 lvehx
 * 31.71 lvewx */
bool jit_op_lvex(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_elem_ldst(op, xo == 7 ? 1 : xo == 39 ? 2 : 4, false);
	return true;
}

/* 31.135 stvebx vS,rA,rB
 * 31.167 stvehx
 * 31.199 stvewx */
bool jit_op_stvex(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_elem_ldst(op, xo == 135 ? 1 : xo == 167 ? 2 : 4, true);
	return true;
}

/* 31.6 lvsl vD,rA,rB
 * 31.38 lvsr */
bool jit_op_lvs(uint32_t op, uint32_t pc) {
	uint32_t xo = PPC_XO(op);
	emit_vec_lvs(op, xo == 6);
	return true;
}

/* The floating-point ones: see emit_vfp_flush and emit_vfp_store */
/* 4.10 vaddfp FADD
 * 4.74 vsubfp FSUB
 * 4.1034 vmaxfp FMAX
 * 4.1098 vminfp FMIN */
bool jit_op_vfp_arith(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t insn = vxo == 10 ? 0x4E20D400 : vxo == 74 ? 0x4EA0D400 : vxo == 1034 ? 0x4E20F400 : 0x4EA0F400;
	/* The larger or smaller of two flushed sources needs no flush,
	 * and no rounding */
	const bool out = vxo == 10 || vxo == 74;
	if (!jit_nan_fixup_room()) return false;
	if (out) emit_vfp_rn_test(pc);
	const uint32_t src[2] = { va, vb };
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl || out) emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit_vfp_flush(fl);
	emit_vfp_flags_save();
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_vfp_store(0, vd, out, src, 2);
	return true;
}

/* 4.198
 * 4.198 | 0x400 vcmpeqfp[.] FCMEQ
 * 4.454
 * 4.454 | 0x400 vcmpgefp[.] FCMGE
 * 4.710
 * 4.710 | 0x400 vcmpgtfp[.] FCMGT */
bool jit_op_vcmpfp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* A NaN compares false, as AltiVec has it; only NJ to honour */
	const uint32_t xo = vxo & 0x3FF;
	uint32_t insn = xo == 198 ? 0x4E20E400 : xo == 454 ? 0x6E20E400 : 0x6EA0E400;
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit_vfp_flush(fl);
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_store_vr(0,vd);
	jit_vr_flushed |= 1u << vd;	/* all ones or zeros */
	if (vxo & 0x400) emit_vcmp_cr6(0, true);
	return true;
}

/* The integer compares, and their record forms */
/* 4.6
 * 4.6 | 0x400 vcmpequb[.] CMEQ.16B
 * 4.70
 * 4.70 | 0x400 vcmpequh[.] CMEQ.8H
 * 4.134
 * 4.134 | 0x400 vcmpequw[.] CMEQ.4S
 * 4.518
 * 4.518 | 0x400 vcmpgtub[.] CMHI.16B
 * 4.582
 * 4.582 | 0x400 vcmpgtuh[.] CMHI.8H
 * 4.646
 * 4.646 | 0x400 vcmpgtuw[.] CMHI.4S
 * 4.774
 * 4.774 | 0x400 vcmpgtsb[.] CMGT.16B
 * 4.838
 * 4.838 | 0x400 vcmpgtsh[.] CMGT.8H
 * 4.902
 * 4.902 | 0x400 vcmpgtsw[.] CMGT.4S */
bool jit_op_vcmp_int(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t xo = vxo & 0x3FF;
	const uint32_t size = (xo >> 6) & 3;	/* 0, 1, 2: bytes, halfwords, words */
	const uint32_t insn = (xo < 512 ? 0x6E208C00 : xo < 768 ? 0x6E203400 : 0x4E203400) | (size << 22);
	emit_load_vr(0,va); emit_load_vr(1,vb);
	emit32(insn|(1<<16)|(0<<5)|0);
	emit_store_vr(0,vd);
	if (vxo & 0x400) emit_vcmp_cr6(0, true);
	return true;
}

/* 4.1284 */
bool jit_op_vnor(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit32(0x4EA01C00|(1<<16)|(0<<5)|0); emit32(0x6E205800|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* The estimates (AltiVec PEM, pp. 6-124, 6-132, 6-68, 6-70): the
 * manual leaves their precision open, and the interpreter's model
 * gives the single-precision function, rounded to nearest in any
 * mode. FRECPE and FRSQRTE are other functions. vrefp is 1 / x, one
 * FDIV; vrsqrtefp is 1 / sqrt(x), FSQRT then FDIV, rounded twice as
 * the model rounds it. Both round by FPCR, so they run behind the
 * test of RN. A NaN source gives itself, made quiet; a negative
 * number under vrsqrtefp gives the default NaN (emit_vfp_store). */
/* 4.266 vrefp
 * 4.330 vrsqrtefp */
bool jit_op_vrefp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	if (!jit_nan_fixup_room()) return false;
	emit_vfp_rn_test(pc);
	const uint32_t src[1] = { vb };
	emit_vfp_load_vscr();
	emit_load_vr(0, vb);
	emit_vfp_flush(vfp_to_flush(vb, 0));
	emit_vfp_flags_save();
	if (vxo == 330) emit32(0x6EA1F800);	/* FSQRT v0.4s, v0.4s */
	emit32(0x4F03F601);					/* FMOV v1.4s, #1.0 */
	emit32(0x6E20FC20);					/* FDIV v0.4s, v1.4s, v0.4s */
	emit_vfp_store(0, vd, true, src, 1);
	return true;
}

/* vexptefp and vlogefp: exp2f and log2f have no NEON form, so
 * these call the model, as the interpreter runs it. */
/* 4.394, 4.458 */
bool jit_op_vexptefp(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	emit_vfp_model_call(op, vd);
	return true;
}

/* The roundings to an integer (pp. 6-125 to 6-128) each name their
 * own rounding: vrfin to nearest, ties to even (Table 6-2, p. 6-4),
 * vrfiz toward zero, vrfip toward +infinity and vrfim toward
 * -infinity. FRINTN, FRINTZ, FRINTP and FRINTM round so whatever
 * FPCR says, so these need no test of RN. The result is an integer,
 * a zero of the source's sign, an infinity or a NaN: never a
 * denormal, so there is nothing to flush after. */
/* 4.522 vrfin FRINTN
 * 4.586 vrfiz FRINTZ
 * 4.650 vrfip FRINTP
 * 4.714 vrfim FRINTM */
bool jit_op_vrfi(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	const uint32_t insn = vxo == 522 ? 0x4E218800 : vxo == 586 ? 0x4EA19800
						: vxo == 650 ? 0x4EA18800 : 0x4E219800;
	if (!jit_nan_fixup_room()) return false;
	const uint32_t src[1] = { vb };
	const uint32_t fl = vfp_to_flush(vb, 0);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0, vb);
	emit_vfp_flush(fl);
	emit32(insn);						/* FRINTx v0.4s, v0.4s */
	emit_vfp_store(0, vd, false, src, 1);
	return true;
}

/* 4.908 */
bool jit_op_vspltisw(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s); emit32(0x4E040C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.844 */
bool jit_op_vspltish(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s&0xFFFF); emit32(0x4E020C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.780 */
bool jit_op_vspltisb(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	int32_t s=((va&0x1F)|(va&0x10?0xFFFFFFE0:0)); emit_load_imm32(RTMP0,s&0xFF); emit32(0x4E010C00|(RTMP0<<5)|0); emit_store_vr(0,vd); return true;
}

/* The element shifts and rotates: vslb, vslh, vslw (AltiVec PEM,
 * pp. 6-135, 6-137, 6-139), vsrb, vsrh, vsrw (pp. 6-151, 6-152,
 * 6-154), vsrab, vsrah, vsraw (pp. 6-148 to 6-150), vrlb, vrlh, vrlw
 * (pp. 6-129 to 6-131). Each element of vA moves by the low 3, 4 or
 * 5 bits of the same element of vB. USHL and SSHL shift each element
 * by the low byte of the same element of the second source, read as
 * signed: left when positive, right when negative, and USHL gives 0
 * for a shift of the element's size or more either way. So the count
 * is masked in every byte, then negated for a right shift. A rotate
 * is v << n | v >> (size - n): ORN of n with the mask gives n - size
 * in the low byte, and for n = 0 that right shift gives 0. */
/* 4.260, 4.324, 4.388, 4.516, 4.580, 4.644, 4.772, 4.836, 4.900, 4.4, 4.68, 4.132 */
bool jit_op_vshift(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;			/* 0 bytes, 1 halfwords, 2 words */
	const uint32_t kind = vxo >> 8;				/* 0 rotate, 1 left, 2 right, 3 algebraic right */
	const uint32_t mask = (8u << size) - 1;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4F00E400 | (mask << 5) | 2);					/* MOVI v2.16b, #mask */
	emit32(0x4E201C00 | (2 << 16) | (1 << 5) | 1);			/* AND v1.16b, v1.16b, v2.16b */
	if (kind == 0) {
		emit32(0x4EE01C00 | (2 << 16) | (1 << 5) | 3);		/* ORN v3.16b, v1.16b, v2.16b */
		emit32(0x6E204400 | (size << 22) | (1 << 16) | (0 << 5) | 4);	/* USHL v4, v0, v1 */
		emit32(0x6E204400 | (size << 22) | (3 << 16) | (0 << 5) | 0);	/* USHL v0, v0, v3 */
		emit32(0x4EA01C00 | (4 << 16) | (0 << 5) | 0);		/* ORR v0.16b, v0.16b, v4.16b */
	} else {
		if (kind >= 2)
			emit32(0x6E20B800 | (1 << 5) | 1);				/* NEG v1.16b, v1.16b */
		emit32((kind == 3 ? 0x4E204400 : 0x6E204400) | (size << 22) | (1 << 16) | (0 << 5) | 0);	/* SSHL or USHL v0, v0, v1 */
	}
	emit_store_vr(0, vd);
	return true;
}

/* 4.524 vspltb DUP.16B */
bool jit_op_vspltb(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	static const uint8_t lane_map[16] = { 3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12 };
	uint32_t idx = lane_map[va & 15]; /* source is V16QIm/ev_mixed */
	emit_load_vr(0,vb); emit32(0x4E010400|((idx*2+1)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.588 vsplth DUP.8H */
bool jit_op_vsplth(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	static const uint8_t lane_map[8] = { 1,0,3,2,5,4,7,6 };
	uint32_t idx = lane_map[va & 7]; /* source is V8HIm/ev_mixed */
	emit_load_vr(0,vb); emit32(0x4E020400|((idx*4+2)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.652 vspltw DUP.4S */
bool jit_op_vspltw(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t idx=va & 3; emit_load_vr(0,vb); emit32(0x4E040400|((idx*8+4)<<16)|(0<<5)|0); emit_store_vr(0,vd); return true;
}

/* 4.966, 4.966 | 0x400 */
bool jit_op_vcmpbfp(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vcmpbfp[.] (AltiVec PEM, p. 6-52): bit 0 of a word is set when
	 * not vA <= vB, bit 1 when not vA >= -vB; a NaN sets both (3.2.4.1,
	 * p. 3-13), as a compare with it is false. NJ as the others. */
	const uint32_t fl = vfp_to_flush(va, 0) | vfp_to_flush(vb, 1);
	if (fl) emit_vfp_load_vscr();
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit_vfp_flush(fl);
	emit32(0x6E20E400 | (0 << 16) | (1 << 5) | 2);		/* FCMGE v2.4s, v1.4s, v0.4s: vB >= vA */
	emit32(0x6EA0F800 | (1 << 5) | 3);					/* FNEG v3.4s, v1.4s */
	emit32(0x6E20E400 | (3 << 16) | (0 << 5) | 3);		/* FCMGE v3.4s, v0.4s, v3.4s: vA >= -vB */
	emit32(0x4F046404);									/* MOVI v4.4s, #0x80, LSL #24 */
	emit32(0x4F026405);									/* MOVI v5.4s, #0x40, LSL #24 */
	emit32(0x4E601C00 | (2 << 16) | (4 << 5) | 4);		/* BIC v4.16b, v4.16b, v2.16b */
	emit32(0x4E601C00 | (3 << 16) | (5 << 5) | 5);		/* BIC v5.16b, v5.16b, v3.16b */
	emit32(0x4EA01C00 | (5 << 16) | (4 << 5) | 4);		/* ORR v4.16b, v4.16b, v5.16b */
	emit_store_vr(4, vd);
	jit_vr_flushed |= 1u << vd;	/* 0, -0, 2 or -2 */
	if (vxo & 0x400) emit_vcmp_cr6(4, false);
	return true;
}

/* The saturating adds and subtracts: vaddsbs, vaddshs, vaddsws,
 * vaddubs, vadduhs, vadduws (AltiVec PEM, pp. 6-32 to 6-34, 6-36,
 * 6-38, 6-40), vsubsbs, vsubshs, vsubsws, vsububs, vsubuhs, vsubuws
 * (pp. 6-157 to 6-159, 6-161, 6-163, 6-165): the result clamped to
 * the element's range, and SAT set when a lane is clamped. SQADD,
 * UQADD, SQSUB and UQSUB clamp the same way; a lane's clamped result
 * differs from the wrapped one exactly when it was clamped, since the
 * true result is then out of range by less than the range's size. */
/* 4.512, 4.576, 4.640, 4.768, 4.832, 4.896, 4.1536, 4.1600, 4.1664, 4.1792, 4.1856, 4.1920 */
bool jit_op_vaddsub_sat(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;			/* 0 bytes, 1 halfwords, 2 words */
	const bool sgn = vxo & 256, sub = vxo & 1024;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32((sgn ? 0x4E200C00 : 0x6E200C00) | (sub ? 0x2000 : 0) | (size << 22) | (1 << 16) | (0 << 5) | 2);	/* SQADD, UQADD, SQSUB or UQSUB v2, v0, v1 */
	emit32((sub ? 0x6E208400 : 0x4E208400) | (size << 22) | (1 << 16) | (0 << 5) | 3);	/* SUB or ADD v3, v0, v1 */
	emit32(0x6E201C00 | (2 << 16) | (3 << 5) | 3);			/* EOR v3.16b, v3.16b, v2.16b */
	emit_vsat(3);
	emit_store_vr(2, vd);
	return true;
}

/* vmrghb, vmrghh, vmrghw, vmrglb, vmrglh, vmrglw (AltiVec PEM,
 * pp. 6-89 to 6-94): vD takes elements of vA and vB in turn, from
 * the high (first) or the low half. In a VR in regs, word element e
 * is lane e, halfword element e lane e^1, byte element e lane e^3.
 * Words are ZIP1/ZIP2 of vA, vB. Halfwords and bytes are ZIP1/ZIP2
 * of vB, vA, which puts each pair of elements in the right word but
 * swaps the words of each doubleword: REV64 .4S puts them back. */
/* 4.12, 4.76, 4.140, 4.268, 4.332, 4.396 */
bool jit_op_vmrg(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const uint32_t size = (vxo >> 6) & 3;						/* 0 bytes, 1 halfwords, 2 words */
	const uint32_t zip = ((vxo & 256) ? 0x4E007800 : 0x4E003800) | (size << 22);	/* ZIP2 : ZIP1 */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	if (size == 2)
		emit32(zip | (1 << 16) | (0 << 5) | 2);				/* ZIP v2.4s, v0.4s, v1.4s */
	else {
		emit32(zip | (0 << 16) | (1 << 5) | 2);				/* ZIP v2, v1, v0 */
		emit32(0x4EA00800 | (2 << 5) | 2);					/* REV64 v2.4s, v2.4s */
	}
	emit_store_vr(2, vd);
	return true;
}

/* 4.778, 4.842 */
bool jit_op_vcfx(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vcfux, vcfsx (AltiVec PEM, pp. 6-50, 6-49): vB's words as
	 * fixed-point numbers with UIMM fraction bits, rounded to
	 * nearest. SCVTF and UCVTF round once, by FPCR, so they run
	 * behind the test of RN (emit_vfp_rn_test); the result is never
	 * a NaN or a denormal. */
	const uint32_t uimm = va;
	const bool u = vxo == 778;
	emit_vfp_rn_test(pc);
	emit_load_vr(0, vb);
	emit_vfp_flags_save();
	if (uimm)
		emit32((u ? 0x6F00E400 : 0x4F00E400) | ((64 - uimm) << 16));	/* UCVTF/SCVTF v0.4s, v0.4s, #UIMM */
	else
		emit32(u ? 0x6E21D800 : 0x4E21D800);						/* UCVTF/SCVTF v0.4s, v0.4s */
	emit_store_vr(0, vd);
	jit_vr_flushed |= 1u << vd;
	return true;
}

/* 4.846, 4.974 */
bool jit_op_vupkpx(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	/* vupkhpx, vupklpx (AltiVec PEM, pp. 6-171, 6-174): each of
	 * halfword elements 0-3 (4-7) of vB, a 1/5/5/5 pixel, becomes a
	 * word: its first bit spread over the first byte, each 5-bit
	 * field zero-extended to a byte. Halfword element e is at lane
	 * e ^ 1, so SXTL gives word lane w element w ^ 1 sign-extended,
	 * and REV64 puts each in its place; the sign extension is the
	 * first byte, and the fields go to bits 16, 8 and 0. */
	emit_load_vr(0, vb);
	emit32(0x0F10A400 | (vxo == 974 ? 0x40000000 : 0) | (0 << 5) | 1);	/* SXTL or SXTL2 v1.4s, v0 */
	emit32(0x4EA00800 | (1 << 5) | 1);						/* REV64 v1.4s, v1.4s */
	emit32(0x4F0767E0 | 4);									/* MOVI v4.4s, #0xff, LSL #24 */
	emit32(0x4E201C00 | (4 << 16) | (1 << 5) | 3);			/* AND v3.16b, v1.16b, v4.16b */
	emit32(0x4F0007E0 | 4);									/* MOVI v4.4s, #0x1f */
	emit32(0x4E201C00 | (4 << 16) | (1 << 5) | 2);			/* AND v2.16b, v1.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit32(0x4F005400 | ((32 + 3) << 16) | (1 << 5) | 2);	/* SHL v2.4s, v1.4s, #3 */
	emit32(0x4F0027E0 | 4);									/* MOVI v4.4s, #0x1f, LSL #8 */
	emit32(0x4E201C00 | (4 << 16) | (2 << 5) | 2);			/* AND v2.16b, v2.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit32(0x4F005400 | ((32 + 6) << 16) | (1 << 5) | 2);	/* SHL v2.4s, v1.4s, #6 */
	emit32(0x4F0047E0 | 4);									/* MOVI v4.4s, #0x1f, LSL #16 */
	emit32(0x4E201C00 | (4 << 16) | (2 << 5) | 2);			/* AND v2.16b, v2.16b, v4.16b */
	emit32(0x4EA01C00 | (2 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v2.16b */
	emit_store_vr(3, vd);
	return true;
}

/* 4.906, 4.970 */
bool jit_op_vctxs(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vctuxs, vctsxs (AltiVec PEM, pp. 6-66, 6-65): vB times 2^UIMM,
	 * rounded toward zero and saturated, as FCVTZU and FCVTZS do; a
	 * NaN gives 0 and leaves SAT (3.2.4.1, p. 3-13). SAT is set for a
	 * lane at least 2^31 (2^32) or, rounded, below -2^31 (0): vB at
	 * least 2^(31-UIMM) (2^(32-UIMM)) or below -2^(31-UIMM) (at most
	 * -2^-UIMM), compares that a NaN fails. */
	const uint32_t uimm = va;
	const bool u = vxo == 906;
	emit_load_vr(0, vb);
	emit_vfp_flags_save();
	if (uimm)
		emit32((u ? 0x6F00FC00 : 0x4F00FC00) | ((64 - uimm) << 16) | (0 << 5) | 1);	/* FCVTZU/FCVTZS v1.4s, v0.4s, #UIMM */
	else
		emit32((u ? 0x6EA1B800 : 0x4EA1B800) | (0 << 5) | 1);						/* FCVTZU/FCVTZS v1.4s, v0.4s */
	emit_load_imm32(RTMP0, (int32_t)(((u ? 159u : 158u) - uimm) << 23));
	emit32(0x4E040C00 | (RTMP0 << 5) | 2);						/* DUP v2.4s, w0: the upper bound */
	emit_load_imm32(RTMP0, (int32_t)(0x80000000u | (((u ? 127u : 158u) - uimm) << 23)));
	emit32(0x4E040C00 | (RTMP0 << 5) | 3);						/* DUP v3.4s, w0: the lower bound */
	emit32(0x6E20E400 | (2 << 16) | (0 << 5) | 2);				/* FCMGE v2.4s, v0.4s, v2.4s */
	emit32((u ? 0x6E20E400 : 0x6EA0E400) | (0 << 16) | (3 << 5) | 3);	/* FCMGE (u) or FCMGT v3.4s, v3.4s, v0.4s */
	emit32(0x4EA01C00 | (3 << 16) | (2 << 5) | 2);				/* ORR v2.16b, v2.16b, v3.16b */
	emit_vsat(2);
	emit_store_vr(1, vd);
	return true;
}

/* The even and odd multiplies: vmulesb, vmulesh, vmuleub, vmuleuh,
 * vmulosb, vmulosh, vmuloub, vmulouh (AltiVec PEM, pp. 6-101 to
 * 6-108): the full product of each even (or odd) element pair, in
 * the element twice as wide. An odd element is the low half of a
 * host lane twice as wide (byte element e is lane e^3, halfword
 * element e lane e^1, word element e lane e), and an even one its
 * high half: XTN or SHRN puts them in order, and UMULL or SMULL
 * multiplies them into the wide lanes, in that order too. */
/* 4.8, 4.72, 4.264, 4.328, 4.520, 4.584, 4.776, 4.840 */
bool jit_op_vmul(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const bool even = vxo & 512, sgn = vxo & 256, half = vxo & 64;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	const uint32_t narrow = even ? (half ? 0x0F108400 : 0x0F088400) : (half ? 0x0E612800 : 0x0E212800);
	emit32(narrow | (0 << 5) | 0);				/* SHRN #16, SHRN #8 or XTN v0, v0 */
	emit32(narrow | (1 << 5) | 1);				/* the same of v1 */
	emit32((sgn ? 0x0E20C000 : 0x2E20C000) | (half ? 0x400000 : 0) | (1 << 16) | (0 << 5) | 2);	/* SMULL or UMULL v2, v0, v1 */
	emit_store_vr(2, vd);
	return true;
}

/* 4.14, 4.78, 4.142, 4.206, 4.270, 4.334, 4.398, 4.462 */
bool jit_op_vpk(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* The packs: vpkuhum, vpkuwum (AltiVec PEM, pp. 6-119, 6-121)
	 * keep the low half of each element; vpkuhus, vpkuwus (pp. 6-120,
	 * 6-122), vpkshus, vpkswus (pp. 6-116, 6-118) and vpkshss, vpkswss
	 * (pp. 6-115, 6-117) saturate it, as UQXTN, SQXTUN and SQXTN do,
	 * and set SAT when an element saturates: when the narrowed
	 * element, widened again, differs from the source. vA's elements
	 * make the first half of vD, vB's the second. XTN puts the
	 * narrowed lane L at lane L; the source held element L ^ 1 (bytes)
	 * or L (halfwords) there, and vD wants element E at L ^ 3 (bytes)
	 * or L ^ 1 (halfwords): REV32 on halfwords moves each one so. */
	const uint32_t size = (vxo >> 6) & 1;	/* 0 halfwords to bytes, 1 words to halfwords */
	const uint32_t kind = vxo >> 7;			/* 0 modulo, 1 unsigned, 2 signed to unsigned, 3 signed */
	static const uint32_t narrow[4] = { 0x0E212800, 0x2E214800, 0x2E212800, 0x0E214800 };	/* XTN, UQXTN, SQXTUN, SQXTN */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(narrow[kind] | (size << 22) | (0 << 5) | 2);				/* v2's low half from vA */
	emit32(narrow[kind] | 0x40000000 | (size << 22) | (1 << 5) | 2);	/* the "2" form: v2's high half from vB */
	if (kind) {
		const uint32_t xtl = (kind == 3 ? 0x0F00A400 : 0x2F00A400) | ((8u << size) << 16);	/* SXTL or UXTL */
		emit32(xtl | (2 << 5) | 3);								/* v3: v2's low half widened */
		emit32(xtl | 0x40000000 | (2 << 5) | 4);				/* v4: its high half */
		emit32(0x6E201C00 | (0 << 16) | (3 << 5) | 3);			/* EOR v3.16b, v3.16b, v0.16b */
		emit32(0x6E201C00 | (1 << 16) | (4 << 5) | 4);			/* EOR v4.16b, v4.16b, v1.16b */
		emit32(0x4EA01C00 | (4 << 16) | (3 << 5) | 3);			/* ORR v3.16b, v3.16b, v4.16b */
		emit_vsat(3);
	}
	emit32(0x6E600800 | (2 << 5) | 2);						/* REV32 v2.8h, v2.8h */
	emit_store_vr(2, vd);
	return true;
}

/* 4.526, 4.590, 4.654, 4.718 */
bool jit_op_vupk(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t vb = VR_VB(op);
	/* vupkhsb, vupkhsh, vupklsb, vupklsh (AltiVec PEM, pp. 6-172,
	 * 6-173, 6-175, 6-176): the first (vupkh*) or last half of vB's
	 * elements, sign-extended to twice their size. The first half
	 * sits in the low 8 bytes of regs, the last in the high 8: SXTL or
	 * SXTL2 widens lane L to lane L, which held element L ^ 3 (bytes)
	 * or L ^ 1 (halfwords), and vD wants element E at L ^ 1 (halfwords)
	 * or L (words): REV64 on words moves each one so. */
	const uint32_t size = (vxo >> 6) & 1;	/* 0 bytes to halfwords, 1 halfwords to words */
	emit_load_vr(0, vb);
	emit32(0x0F00A400 | ((vxo & 128) ? 0x40000000 : 0) | ((8u << size) << 16) | (0 << 5) | 1);	/* SXTL or SXTL2 v1, v0 */
	emit32(0x4EA00800 | (1 << 5) | 1);						/* REV64 v1.4s, v1.4s */
	emit_store_vr(1, vd);
	return true;
}

/* 4.452, 4.708 */
bool jit_op_vsl_vsr(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vsl, vsr (AltiVec PEM, pp. 6-134, 6-147): vA, all 128 bits,
	 * shifted left or right by sh, the low 3 bits of vB's last byte
	 * (byte element 15, at +12 in regs; the manual leaves vD undefined
	 * when the other bytes differ, and the interpreter reads only that
	 * one). Word w of vD is word w of vA shifted by sh, ORed with the
	 * next word (vsl) or the one before (vsr) shifted by 32 - sh the
	 * other way; EXT with zero gives that neighbour in lane w, and for
	 * sh = 0 its shift by 32 gives 0. */
	const bool left = vxo == 452;
	emit32(0x39400000 | ((PPCR_VR(vb) + 12) << 10) | (RSTATE << 5) | RTMP1);	/* LDRB w1, vB's byte element 15 */
	emit32(0x12000800 | (RTMP1 << 5) | RTMP1);				/* AND w1, w1, #7 */
	emit32(0x51008000 | (RTMP1 << 5) | RTMP2);				/* SUB w2, w1, #32 */
	if (!left) {
		emit32(0x4B0003E0 | (RTMP1 << 16) | RTMP1);			/* NEG w1, w1 */
		emit32(0x4B0003E0 | (RTMP2 << 16) | RTMP2);			/* NEG w2, w2 */
	}
	emit32(0x4E040C00 | (RTMP1 << 5) | 1);					/* DUP v1.4s, w1 */
	emit32(0x4E040C00 | (RTMP2 << 5) | 2);					/* DUP v2.4s, w2 */
	emit_load_vr(0, va);
	emit32(0x6F00E404);										/* MOVI v4.2d, #0 */
	if (left)
		emit32(0x6E000000 | (4 << 16) | (4 << 11) | (0 << 5) | 3);	/* EXT v3, v0, v4, #4: lane w = word w + 1 */
	else
		emit32(0x6E000000 | (0 << 16) | (12 << 11) | (4 << 5) | 3);	/* EXT v3, v4, v0, #12: lane w = word w - 1 */
	emit32(0x6EA04400 | (1 << 16) | (0 << 5) | 0);			/* USHL v0.4s, v0.4s, v1.4s */
	emit32(0x6EA04400 | (2 << 16) | (3 << 5) | 3);			/* USHL v3.4s, v3.4s, v2.4s */
	emit32(0x4EA01C00 | (3 << 16) | (0 << 5) | 0);			/* ORR v0.16b, v0.16b, v3.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1036, 4.1100 */
bool jit_op_vslo_vsro(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vslo, vsro (AltiVec PEM, pp. 6-138, 6-153): vA shifted left or
	 * right by sh bytes, bits 1-4 of vB's last byte, with zeros in.
	 * Byte element i of vD is element i + sh (i - sh) of vA. Lane L
	 * of vD holds element L ^ 3, so its TBL index is ((L ^ 3) + sh) ^ 3
	 * (or - sh); one out of range, 16 or more, gives 0, and ^ 3 keeps
	 * it so. */
	emit32(0x39400000 | ((PPCR_VR(vb) + 12) << 10) | (RSTATE << 5) | RTMP0);	/* LDRB w0, vB's byte element 15 */
	emit32(0x53031800 | (RTMP0 << 5) | RTMP0);				/* UBFX w0, w0, #3, #4 */
	emit_byte_lanes(1);
	emit32(0x4E010C00 | (RTMP0 << 5) | 2);					/* DUP v2.16b, w0 */
	emit32((vxo == 1036 ? 0x4E208400 : 0x6E208400) | (2 << 16) | (1 << 5) | 1);	/* ADD or SUB v1.16b, v1.16b, v2.16b */
	emit32(0x4F00E462);										/* MOVI v2.16b, #3 */
	emit32(0x6E201C00 | (2 << 16) | (1 << 5) | 1);			/* EOR v1.16b, v1.16b, v2.16b */
	emit_load_vr(0, va);
	emit32(0x4E000000 | (1 << 16) | (0 << 5) | 0);			/* TBL v0.16b, {v0.16b}, v1.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1540 mfvscr (AltiVec PEM, p. 6-23): vD = 96 zero bits || VSCR */
bool jit_op_mfvscr(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	a64_ldr_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
	emit32(0x6F00E400);										/* MOVI v0.2d, #0 */
	emit32(0x4E1C1C00 | (RTMP0 << 5) | 0);					/* INS v0.s[3], w0 */
	emit_store_vr(0, vd);
	return true;
}

/* 4.1604 mtvscr (AltiVec PEM, p. 6-24): VSCR = the last word of vB */
bool jit_op_mtvscr(uint32_t op, uint32_t pc) {
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, vb);
	emit32(0x0E1C3C00 | (0 << 5) | RTMP0);					/* UMOV w0, v0.s[3] */
	a64_str_w_imm(RTMP0, RSTATE, PPCR_OFF(vscr));
	/* The instructions after it run in the new NJ mode (AltiVec PEM,
	 * 2.3.2, p. 2-6): no VR is known to be flushed for that mode */
	jit_vr_flushed = 0;
	return true;
}

/* 4.782 */
bool jit_op_vpkpx(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* vpkpx (AltiVec PEM, pp. 6-113, 6-114): each word of vA, then of
	 * vB, becomes a 1/5/5/5 halfword: the last bit of the word's first
	 * byte, then the top 5 bits of each of its other three bytes.
	 * Counting from the least significant bit: word >> 3 gives bits
	 * 0-4, and SLI puts word >> 11 at bit 5 and word >> 19 (the first
	 * byte's last bit included) at bit 10, keeping the bits below.
	 * XTN keeps the low 16 bits; REV32 puts halfword E at lane E ^ 1. */
	emit_load_vr(0, va); emit_load_vr(1, vb);
	for (uint32_t src = 0; src < 2; src++) {
		const uint32_t dst = src ? 4 : 2;
		emit32(0x6F000400 | ((64 - 3) << 16) | (src << 5) | dst);	/* USHR vdst.4s, vsrc.4s, #3 */
		emit32(0x6F000400 | ((64 - 11) << 16) | (src << 5) | 3);	/* USHR v3.4s, vsrc.4s, #11 */
		emit32(0x6F005400 | ((32 + 5) << 16) | (3 << 5) | dst);	/* SLI vdst.4s, v3.4s, #5 */
		emit32(0x6F000400 | ((64 - 19) << 16) | (src << 5) | 3);	/* USHR v3.4s, vsrc.4s, #19 */
		emit32(0x6F005400 | ((32 + 10) << 16) | (3 << 5) | dst);	/* SLI vdst.4s, v3.4s, #10 */
	}
	emit32(0x0E612800 | (2 << 5) | 5);						/* XTN v5.4h, v2.4s */
	emit32(0x4E612800 | (4 << 5) | 5);						/* XTN2 v5.8h, v4.4s */
	emit32(0x6E600800 | (5 << 5) | 5);						/* REV32 v5.8h, v5.8h */
	emit_store_vr(5, vd);
	return true;
}

/* vsum4ubs, vsum4sbs, vsum4shs (AltiVec PEM, pp. 6-170, 6-168,
 * 6-169): each word of vB plus the elements of vA's word, clamped,
 * with SAT. A word's elements are the lanes of that host word, so
 * pairwise adds (UADDLP, SADDLP) sum them; then UQADD or SQADD. As
 * in the saturating adds, the clamped sum differs from the wrapped
 * one exactly when it was clamped: vA's part is at most 1,020, or
 * 65,536 in size, far less than the range. */
/* 4.1544, 4.1800, 4.1608 */
bool jit_op_vsum4(uint32_t op, uint32_t pc) {
	uint32_t vxo = op & 0x7FF;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	const bool sgn = vxo != 1544;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	if (vxo != 1608)
		emit32((sgn ? 0x4E202800 : 0x6E202800) | (0 << 5) | 3);	/* SADDLP or UADDLP v3.8h, v0.16b */
	emit32((sgn ? 0x4E602800 : 0x6E602800) | ((vxo != 1608 ? 3 : 0) << 5) | 3);	/* SADDLP or UADDLP v3.4s, v3 or v0.8h */
	emit32((sgn ? 0x4EA00C00 : 0x6EA00C00) | (1 << 16) | (3 << 5) | 4);	/* SQADD or UQADD v4.4s, v3.4s, v1.4s */
	emit32(0x4EA08400 | (1 << 16) | (3 << 5) | 5);			/* ADD v5.4s, v3.4s, v1.4s */
	emit32(0x6E201C00 | (4 << 16) | (5 << 5) | 5);			/* EOR v5.16b, v5.16b, v4.16b */
	emit_vsat(5);
	emit_store_vr(4, vd);
	return true;
}

/* vsum2sws (p. 6-167): words 1 and 3 are words 0 and 1 (2 and 3)
 * of vA plus word 1 (3) of vB, clamped, with SAT; words 0 and 2 are
 * 0. Word element e is lane e, so each doubleword holds one sum's
 * words, vB's in its high half. The sums take 34 bits: SAT is the
 * clamped sum, sign-extended, differing from the sum. */
/* 4.1672 */
bool jit_op_vsum2sws(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4EA02800 | (0 << 5) | 3);					/* SADDLP v3.2d, v0.4s */
	emit32(0x4F600400 | (1 << 5) | 4);					/* SSHR v4.2d, v1.2d, #32 */
	emit32(0x4EE08400 | (4 << 16) | (3 << 5) | 3);		/* ADD v3.2d, v3.2d, v4.2d */
	emit32(0x0EA14800 | (3 << 5) | 5);					/* SQXTN v5.2s, v3.2d */
	emit32(0x6F00E400 | 6);								/* MOVI v6.2d, #0 */
	emit32(0x4E803800 | (5 << 16) | (6 << 5) | 7);		/* ZIP1 v7.4s, v6.4s, v5.4s */
	emit32(0x0F20A400 | (5 << 5) | 6);					/* SXTL v6.2d, v5.2s */
	emit32(0x6E201C00 | (3 << 16) | (6 << 5) | 6);		/* EOR v6.16b, v6.16b, v3.16b */
	emit_vsat(6);
	emit_store_vr(7, vd);
	return true;
}

/* vsumsws (p. 6-166): word 3 is the four words of vA plus word 3
 * of vB, clamped, with SAT; the others are 0. In scalar registers,
 * whose writes clear the rest of the vector; then EXT moves the
 * result from word 0 to word 3. */
/* 4.1928 */
bool jit_op_vsumsws(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x4EB03800 | (0 << 5) | 3);					/* SADDLV d3, v0.4s */
	emit32(0x4F20A400 | (1 << 5) | 4);					/* SXTL2 v4.2d, v1.4s */
	emit32(0x5E180400 | (4 << 5) | 4);					/* DUP d4, v4.d[1] */
	emit32(0x5EE08400 | (4 << 16) | (3 << 5) | 3);		/* ADD d3, d3, d4 */
	emit32(0x5EA14800 | (3 << 5) | 5);					/* SQXTN s5, d3 */
	emit32(0x6E002000 | (5 << 16) | (5 << 5) | 6);		/* EXT v6.16b, v5.16b, v5.16b, #4 */
	emit32(0x0F20A400 | (5 << 5) | 7);					/* SXTL v7.2d, v5.2s */
	emit32(0x6E201C00 | (3 << 16) | (7 << 5) | 7);		/* EOR v7.16b, v7.16b, v3.16b */
	emit_vsat(7);
	emit_store_vr(6, vd);
	return true;
}

/* 4.46 vmaddfp: vA*vC + vB, fused (FMLA)
 * 4.47 vnmsubfp: -(vA*vC - vB), fused, so an exact zero comes out -0 */
bool jit_op_vmaddfp(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	if (!jit_nan_fixup_room()) return false;
	emit_vfp_rn_test(pc);
	const uint32_t src[3] = { va, vb, vc };	/* the order of the fields */
	emit_vfp_load_vscr();
	emit_load_vr(0,va); emit_load_vr(1,vc); emit_load_vr(2,vb);
	emit_vfp_flush(vfp_to_flush(va, 0) | vfp_to_flush(vc, 1) | vfp_to_flush(vb, 2));
	if (vao == 47) emit32(0x6EA0F800|(2<<5)|2);	/* FNEG v2.4s, v2.4s */
	emit_vfp_flags_save();
	emit32(0x4E20CC00|(1<<16)|(0<<5)|2);			/* FMLA v2.4s, v0.4s, v1.4s */
	if (vao == 47) emit32(0x6EA0F800|(2<<5)|2);	/* FNEG v2.4s, v2.4s */
	emit_vfp_store(2, vd, true, src, 3);
	return true;
}

/* 4.44 vsldoi (AltiVec PEM, p. 6-136): bytes SH to SH+15 of vA || vB */
bool jit_op_vsldoi(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	/* REV32 gives the architectural byte order (byte element e of a
	 * VR in regs is lane e^3), in which this is EXT; then back. */
	const uint32_t sh = (op >> 6) & 15;
	emit_load_vr(0, va); emit_load_vr(1, vb);
	emit32(0x6E200800 | (0 << 5) | 0);						/* REV32 v0.16b, v0.16b */
	emit32(0x6E200800 | (1 << 5) | 1);						/* REV32 v1.16b, v1.16b */
	emit32(0x6E000000 | (1 << 16) | (sh << 11) | (0 << 5) | 0);	/* EXT v0.16b, v0.16b, v1.16b, #sh */
	emit32(0x6E200800 | (0 << 5) | 0);						/* REV32 v0.16b, v0.16b */
	emit_store_vr(0, vd);
	return true;
}

/* 4.43 vperm — mask control bytes and map PPC architectural lanes to internal lanes before TBL */
bool jit_op_vperm(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit_load_vr(2,vc);
	emit32(0x4F00E7E3); /* MOVI v3.16b,#0x1f */
	emit32(0x4E231C42); /* AND v2.16b,v2.16b,v3.16b */
	emit32(0x4F00E463); /* MOVI v3.16b,#0x03 */
	emit32(0x6E231C42); /* EOR v2.16b,v2.16b,v3.16b (ev_mixed byte map: n -> n^3) */
	emit32(0x4E002000|(2<<16)|(0<<5)|0); /* TBL v0.16b,{v0-v1},v2 */
	emit_store_vr(0,vd); return true;
}

/* 4.42 vsel: BSL mask=vc, true=vb, false=va */
bool jit_op_vsel(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0,va); emit_load_vr(1,vb); emit_load_vr(2,vc); emit32(0x6E601C00|(0<<16)|(1<<5)|2); emit_store_vr(2,vd); return true;
}

/* vmhaddshs, vmhraddshs (AltiVec PEM, pp. 6-79, 6-80): bits 0-16
 * of each halfword product (with 0x4000 added first, in the second),
 * plus vC's halfword, clamped, with SAT. SMULL, SSHR #15 (SRSHR #15
 * adds the 0x4000), SADDW, SQXTN. The sum is within +-65,535, so
 * its low half differs from the clamped one exactly when clamped. */
/* 4.32, 4.33 */
bool jit_op_vmhaddshs(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32(0x0E60C000 | (1 << 16) | (0 << 5) | 3);		/* SMULL v3.4s, v0.4h, v1.4h */
	emit32(0x4E60C000 | (1 << 16) | (0 << 5) | 4);		/* SMULL2 v4.4s, v0.8h, v1.8h */
	emit32((vao == 33 ? 0x4F312400 : 0x4F310400) | (3 << 5) | 3);	/* SRSHR or SSHR v3.4s, v3.4s, #15 */
	emit32((vao == 33 ? 0x4F312400 : 0x4F310400) | (4 << 5) | 4);	/* the same of v4 */
	emit32(0x0E601000 | (2 << 16) | (3 << 5) | 3);		/* SADDW v3.4s, v3.4s, v2.4h */
	emit32(0x4E601000 | (2 << 16) | (4 << 5) | 4);		/* SADDW2 v4.4s, v4.4s, v2.8h */
	emit32(0x0E614800 | (3 << 5) | 5);					/* SQXTN v5.4h, v3.4s */
	emit32(0x4E614800 | (4 << 5) | 5);					/* SQXTN2 v5.8h, v4.4s */
	emit32(0x4E401800 | (4 << 16) | (3 << 5) | 6);		/* UZP1 v6.8h, v3.8h, v4.8h: the low halves */
	emit32(0x6E201C00 | (5 << 16) | (6 << 5) | 6);		/* EOR v6.16b, v6.16b, v5.16b */
	emit_vsat(6);
	emit_store_vr(5, vd);
	return true;
}

/* 4.34 vmladduhm (p. 6-88): the low half of vA * vB + vC */
bool jit_op_vmladduhm(uint32_t op, uint32_t pc) {
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32(0x4E609400 | (1 << 16) | (0 << 5) | 2);		/* MLA v2.8h, v0.8h, v1.8h */
	emit_store_vr(2, vd);
	return true;
}

/* The multiply-sums: vmsumubm, vmsummbm, vmsumuhm, vmsumshm
 * (pp. 6-98, 6-95, 6-99, 6-96), modulo 2^32; vmsumuhs, vmsumshs
 * (pp. 6-100, 6-97) clamped, with SAT. A word element's halfwords
 * or bytes are the lanes of that host word, so the widening
 * multiplies and pairwise adds keep each word's products together.
 * vmsummbm multiplies signed bytes of vA by unsigned bytes of vB:
 * each product fits a signed halfword. */
/* 4.36, 4.37, 4.38, 4.40 */
bool jit_op_vmsum(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	if (vao == 36) {
		emit32(0x2E20C000 | (1 << 16) | (0 << 5) | 3);	/* UMULL v3.8h, v0.8b, v1.8b */
		emit32(0x6E20C000 | (1 << 16) | (0 << 5) | 4);	/* UMULL2 v4.8h, v0.16b, v1.16b */
	} else if (vao == 37) {
		emit32(0x0F08A400 | (0 << 5) | 3);				/* SXTL v3.8h, v0.8b */
		emit32(0x4F08A400 | (0 << 5) | 4);				/* SXTL2 v4.8h, v0.16b */
		emit32(0x2F08A400 | (1 << 5) | 5);				/* UXTL v5.8h, v1.8b */
		emit32(0x6F08A400 | (1 << 5) | 6);				/* UXTL2 v6.8h, v1.16b */
		emit32(0x4E609C00 | (5 << 16) | (3 << 5) | 3);	/* MUL v3.8h, v3.8h, v5.8h */
		emit32(0x4E609C00 | (6 << 16) | (4 << 5) | 4);	/* MUL v4.8h, v4.8h, v6.8h */
	} else {
		emit32((vao == 38 ? 0x2E60C000 : 0x0E60C000) | (1 << 16) | (0 << 5) | 3);	/* UMULL or SMULL v3.4s, v0.4h, v1.4h */
		emit32((vao == 38 ? 0x6E60C000 : 0x4E60C000) | (1 << 16) | (0 << 5) | 4);	/* UMULL2 or SMULL2 v4.4s, v0.8h, v1.8h */
	}
	if (vao == 36 || vao == 37) {
		emit32((vao == 36 ? 0x6E602800 : 0x4E602800) | (3 << 5) | 3);	/* UADDLP or SADDLP v3.4s, v3.8h */
		emit32((vao == 36 ? 0x6E602800 : 0x4E602800) | (4 << 5) | 4);	/* the same of v4 */
	}
	emit32(0x4EA0BC00 | (4 << 16) | (3 << 5) | 3);		/* ADDP v3.4s, v3.4s, v4.4s */
	emit32(0x4EA08400 | (3 << 16) | (2 << 5) | 2);		/* ADD v2.4s, v2.4s, v3.4s */
	emit_store_vr(2, vd);
	return true;
}

/* vmsumuhs and vmsumshs take the sums in doublewords. Unsigned,
 * SAT is a high word not zero; signed, the sum is within 2^32 of
 * zero, so its low word differs from the clamped one exactly when
 * clamped. */
/* 4.39, 4.41 */
bool jit_op_vmsum_sat(uint32_t op, uint32_t pc) {
	uint32_t vao = op & 0x3F;
	uint32_t vd = VR_VD(op);
	uint32_t va = VR_VA(op);
	uint32_t vb = VR_VB(op);
	uint32_t vc = VR_VC(op);
	const bool u = vao == 39;
	emit_load_vr(0, va); emit_load_vr(1, vb); emit_load_vr(2, vc);
	emit32((u ? 0x2E60C000 : 0x0E60C000) | (1 << 16) | (0 << 5) | 3);	/* UMULL or SMULL v3.4s, v0.4h, v1.4h */
	emit32((u ? 0x6E60C000 : 0x4E60C000) | (1 << 16) | (0 << 5) | 4);	/* UMULL2 or SMULL2 v4.4s, v0.8h, v1.8h */
	emit32((u ? 0x6EA02800 : 0x4EA02800) | (3 << 5) | 3);				/* UADDLP or SADDLP v3.2d, v3.4s */
	emit32((u ? 0x6EA02800 : 0x4EA02800) | (4 << 5) | 4);				/* the same of v4 */
	emit32((u ? 0x2EA01000 : 0x0EA01000) | (2 << 16) | (3 << 5) | 3);	/* UADDW or SADDW v3.2d, v3.2d, v2.2s */
	emit32((u ? 0x6EA01000 : 0x4EA01000) | (2 << 16) | (4 << 5) | 4);	/* UADDW2 or SADDW2 v4.2d, v4.2d, v2.4s */
	emit32((u ? 0x2EA14800 : 0x0EA14800) | (3 << 5) | 5);				/* UQXTN or SQXTN v5.2s, v3.2d */
	emit32((u ? 0x6EA14800 : 0x4EA14800) | (4 << 5) | 5);				/* UQXTN2 or SQXTN2 v5.4s, v4.2d */
	if (u)
		emit32(0x4E805800 | (4 << 16) | (3 << 5) | 6);	/* UZP2 v6.4s, v3.4s, v4.4s: the high words */
	else {
		emit32(0x4E801800 | (4 << 16) | (3 << 5) | 6);	/* UZP1 v6.4s, v3.4s, v4.4s: the low words */
		emit32(0x6E201C00 | (5 << 16) | (6 << 5) | 6);	/* EOR v6.16b, v6.16b, v5.16b */
	}
	emit_vsat(6);
	emit_store_vr(5, vd);
	return true;
}

#endif /* __aarch64__ */
