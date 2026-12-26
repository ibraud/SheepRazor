/*
 *  encode_test.cpp - the AArch64 instruction words of a64-encode.h
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2
 *  or later.
 *
 *  Each encoder's word against the word an assembler gives for the same
 *  instruction (clang's, for arm64; the instruction is in the comment).
 *  Nothing is executed, so this runs on any host.
 *  Run it with tests/jit/run.sh encode.
 */

#include <stdio.h>
#include "a64-encode.h"

static int failures, checks;

static void check(const char *insn, uint32_t got, uint32_t want)
{
	checks++;
	if (got == want)
		return;
	failures++;
	printf("FAIL: %s: %08x, the assembler gives %08x\n", insn, got, want);
}

#define CHECK(insn, call, want) check(insn, call, want)

int main(void)
{
	CHECK("mov x0, x1", a64_enc_mov_reg(0, 1), 0xaa0103e0);
	CHECK("mov x21, x30", a64_enc_mov_reg(21, 30), 0xaa1e03f5);
	CHECK("mov w0, w1", a64_enc_mov_w_reg(0, 1), 0x2a0103e0);
	CHECK("mov w28, w3", a64_enc_mov_w_reg(28, 3), 0x2a0303fc);
	CHECK("mvn w0, w1", a64_enc_mvn_w(0, 1), 0x2a2103e0);
	CHECK("mvn w19, w25", a64_enc_mvn_w(19, 25), 0x2a3903f3);
	CHECK("movz x0, #0x1234", a64_enc_movz(0, 0x1234, 0), 0xd2824680);
	CHECK("movz x1, #0xffff, lsl #16", a64_enc_movz(1, 0xffff, 1), 0xd2bfffe1);
	CHECK("movz x16, #0xabcd, lsl #48", a64_enc_movz(16, 0xabcd, 3), 0xd2f579b0);
	CHECK("movk x0, #0x5678, lsl #32", a64_enc_movk(0, 0x5678, 2), 0xf2cacf00);
	CHECK("movk x4, #0x1, lsl #16", a64_enc_movk(4, 1, 1), 0xf2a00024);

	CHECK("add w0, w1, w2", a64_enc_add_w(0, 1, 2), 0x0b020020);
	CHECK("add w21, w28, w3", a64_enc_add_w(21, 28, 3), 0x0b030395);
	CHECK("adds w0, w1, w2", a64_enc_adds_w(0, 1, 2), 0x2b020020);
	CHECK("sub w0, w1, w2", a64_enc_sub_w(0, 1, 2), 0x4b020020);
	CHECK("subs w0, w1, w2", a64_enc_subs_w(0, 1, 2), 0x6b020020);
	CHECK("subs w19, w20, w21", a64_enc_subs_w(19, 20, 21), 0x6b150293);
	CHECK("and w3, w4, w5", a64_enc_and_w(3, 4, 5), 0x0a050083);
	CHECK("orr w0, w1, w2", a64_enc_orr_w(0, 1, 2), 0x2a020020);
	CHECK("eor w0, w1, w2", a64_enc_eor_w(0, 1, 2), 0x4a020020);
	CHECK("bic w0, w1, w2", a64_enc_bic_w(0, 1, 2), 0x0a220020);
	CHECK("orn w0, w1, w2", a64_enc_orn_w(0, 1, 2), 0x2a220020);
	CHECK("lslv w0, w1, w2", a64_enc_lslv_w(0, 1, 2), 0x1ac22020);
	CHECK("lsrv w27, w1, w22", a64_enc_lsrv_w(27, 1, 22), 0x1ad6243b);
	CHECK("rev w0, w1", a64_enc_rev_w(0, 1), 0x5ac00820);
	CHECK("rev16 w2, w3", a64_enc_rev16_w(2, 3), 0x5ac00462);
	CHECK("cmp w1, #0", a64_enc_cmp_w_zero(1), 0x7100003f);
	CHECK("cmp w19, #0", a64_enc_cmp_w_zero(19), 0x7100027f);
	CHECK("csel w0, w1, w2, eq", a64_enc_csel_w(0, 1, 2, 0x0), 0x1a820020);
	CHECK("csel w2, w0, w2, lt", a64_enc_csel_w(2, 0, 2, 0xb), 0x1a82b002);
	CHECK("csel w2, w1, w2, gt", a64_enc_csel_w(2, 1, 2, 0xc), 0x1a82c022);
	CHECK("cmp w1, #0x7ff", a64_enc_cmp_w_imm(1, 0x7ff), 0x711ffc3f);
	CHECK("cmp w21, #4095", a64_enc_cmp_w_imm(21, 4095), 0x713ffebf);
	CHECK("cmn w3, #1", a64_enc_cmn_w_imm(3, 1), 0x3100047f);
	CHECK("cmn w22, #4095", a64_enc_cmn_w_imm(22, 4095), 0x313ffedf);
	CHECK("csinc w0, w0, w0, ge", a64_enc_csinc_w(0, 0, 0, 0xa), 0x1a80a400);
	CHECK("csinc w0, w0, w0, hs", a64_enc_csinc_w(0, 0, 0, 0x2), 0x1a802400);
	CHECK("csinc w5, w6, w7, lt", a64_enc_csinc_w(5, 6, 7, 0xb), 0x1a87b4c5);
	CHECK("cset w0, ne", a64_enc_cset_w(0, 0x1), 0x1a9f07e0);
	CHECK("cset w2, eq", a64_enc_cset_w(2, 0x0), 0x1a9f17e2);
	CHECK("cset w3, lo", a64_enc_cset_w(3, 0x3), 0x1a9f27e3);
	CHECK("bfi w1, w2, #28, #4", a64_enc_bfi_w(1, 2, 28, 4), 0x33040c41);
	CHECK("bfi w1, w2, #0, #4", a64_enc_bfi_w(1, 2, 0, 4), 0x33000c41);
	CHECK("bfi w1, w2, #4, #4", a64_enc_bfi_w(1, 2, 4, 4), 0x331c0c41);
	CHECK("tst w1, #0x80000000", a64_enc_tst_w_bit(1, 31), 0x7201003f);
	CHECK("tst w3, #0x1", a64_enc_tst_w_bit(3, 0), 0x7200007f);
	CHECK("tst w1, #0x4000", a64_enc_tst_w_bit(1, 14), 0x7212003f);
	CHECK("tbz w1, #31, .+8", a64_enc_tbz_w(1, 31, 2), 0x36f80041);
	CHECK("tbnz w1, #0, .+8", a64_enc_tbnz_w(1, 0, 2), 0x37000041);
	CHECK("tbz w0, #28, .+0x7ffc", a64_enc_tbz_w(0, 28, 0x1fff), 0x36e3ffe0);
	CHECK("tbnz w2, #3, .+12", a64_enc_tbnz_w(2, 3, 3), 0x37180062);
	CHECK("tbz w1, #5, .-8", a64_enc_tbz_w(1, 5, -2), 0x362fffc1);
	CHECK("tbnz w19, #30, .-0x8000", a64_enc_tbnz_w(19, 30, -0x2000), 0x37f40013);

	CHECK("ldr w1, [x20, #8]", a64_enc_ldr_w_imm(1, 20, 8), 0xb9400a81);
	CHECK("ldr w0, [x20, #1092]", a64_enc_ldr_w_imm(0, 20, 1092), 0xb9444680);
	CHECK("str w1, [x20, #8]", a64_enc_str_w_imm(1, 20, 8), 0xb9000a81);
	CHECK("str w28, [x20, #124]", a64_enc_str_w_imm(28, 20, 124), 0xb9007e9c);
	CHECK("stp x29, x30, [sp, #-16]!", a64_enc_stp_pre(29, 30, 31, -16), 0xa9bf7bfd);
	CHECK("stp x19, x20, [sp, #-16]!", a64_enc_stp_pre(19, 20, 31, -16), 0xa9bf53f3);
	CHECK("ldp x29, x30, [sp], #16", a64_enc_ldp_post(29, 30, 31, 16), 0xa8c17bfd);
	CHECK("ldp x27, x28, [sp], #16", a64_enc_ldp_post(27, 28, 31, 16), 0xa8c173fb);

	CHECK("br x4", a64_enc_br(4), 0xd61f0080);
	CHECK("ret", a64_enc_ret(), 0xd65f03c0);

	printf("encode: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
