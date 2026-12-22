/*
 *  a64-jit-regs.h — the AArch64 JIT's register conventions, and where the
 *  PowerPC registers are in memory
 *
 *  Host registers in compiled code:
 *    x0 to x4    RTMP0 to RTMP4: scratch, and the arguments of helper calls
 *    x9          RVFPSR: the FPSR saved by a block's first vector FP instruction
 *    x15, x17    scratch of the exits (the exit's kind under SS_JIT_STATS)
 *    x16         RMEMBASE: the host address of guest address 0, loaded
 *                before each guest access; never live across a helper call
 *    x19         RCR0: the last record form's result, until CR0 is built
 *    x20         RSTATE: the powerpc_registers of the CPU
 *    x21 to x28  guest GPRs cached by the register allocator (a64-jit-emit.cpp)
 *    v0 to v7    scratch for FP and AltiVec
 *  A block is called as void block(powerpc_registers *regs) and saves x19
 *  to x28, x29 and x30 in its prologue; a chained block is entered after
 *  its prologue, on the first block's frame.
 *
 *  Part of SheepRazor's AArch64 JIT, which began as ppc-jit.cpp, written by
 *  Rui Carmo (https://github.com/rcarmo/macemu-jit, at ba4a541f), GNU GPL,
 *  version 2 or later. Changes for SheepRazor Copyright (C) 2026 Isaac
 *  Braud; a64-jit.cpp lists them.
 */

#ifndef A64_JIT_REGS_H
#define A64_JIT_REGS_H

#include <stddef.h>
#include <stdint.h>
#include "sysdeps.h"
#include "cpu/vm.hpp"
#include "cpu/ppc/ppc-registers.hpp"

/* Host address of guest address 0. Guest memory is reached with
 * LDR Wt,[X16,Wea,UXTW] after X16 is loaded with this. */
static const uint64_t jit_membase = (uint64_t)VMBaseDiff;
#define RMEMBASE 16	/* x16: scratch, never live across a helper call */

/* The host's FPSR flags stand for the FPSCR's sticky bits (fpscr_sync).
 * AltiVec arithmetic changes no FPSCR bit, so what the NEON instructions
 * raise must go. The first vector floating-point instruction of a block
 * saves the FPSR in x9. What the vector instructions raise after that is
 * dropped once, by putting x9 back, at the next point that reads or
 * raises the FPSCR's flags: before a scalar FP instruction (opcode 59 or
 * 63), around each helper call, and at each exit, before a chained
 * branch can be taken. While a block is compiled, jit_vfp_saved says
 * that x9 holds the FPSR as the guest's flags have it at that point. A
 * block is entered only at its start, with nothing saved. */
#define RVFPSR 9

/* ---- Register offsets in powerpc_registers ----
   Taken from this tree's structure. The fields are used with LDR/STR
   unsigned-offset forms, which need the offset to be a multiple of the
   access size and small enough to encode: checked below. */
#define PPCR_OFF(f) ((uint32_t)offsetof(powerpc_registers, f))
#define PPCR_GPR(n) (PPCR_OFF(gpr) + (uint32_t)(n) * 4)
#define PPCR_CR     PPCR_OFF(cr)
#define PPCR_XER    PPCR_OFF(xer)
/* XER is a class {uint8 so, ov, ca, byte_count} — use byte offsets */
#define PPCR_XER_SO   (PPCR_XER + 0)
#define PPCR_XER_OV   (PPCR_XER + 1)
#define PPCR_XER_CA   (PPCR_XER + 2)
#define PPCR_XER_CNT  (PPCR_XER + 3)
#define PPCR_VRSAVE PPCR_OFF(vrsave)
#define PPCR_FPSCR  PPCR_OFF(fpscr)
#define PPCR_LR     PPCR_OFF(lr)
#define PPCR_CTR    PPCR_OFF(ctr)
#define PPCR_PC     PPCR_OFF(pc)
/* The flags word: basic_spcflags's first member is its uint32 mask */
#define PPCR_SPCFLAGS PPCR_OFF(spcflags)
static_assert(offsetof(powerpc_registers, spcflags) % 4 == 0 && offsetof(powerpc_registers, spcflags) < 4096 * 4, "spcflags in LDR range");
static_assert(sizeof(powerpc_cr_register) == 4, "CR is read as one word");
static_assert(sizeof(powerpc_xer_register) == 4, "XER fields are read as bytes so, ov, ca, byte_count");
static_assert(offsetof(powerpc_registers, gpr) == 0, "GPRs first");
static_assert(offsetof(powerpc_registers, cr) % 4 == 0 && offsetof(powerpc_registers, pc) < 4096 * 4, "word fields in LDR range");
static_assert(offsetof(powerpc_registers, fpr) % 8 == 0 && offsetof(powerpc_registers, fpr) + 32 * 8 < 4096 * 8, "FPRs in LDR D range");
static_assert(offsetof(powerpc_registers, vr) % 16 == 0 && offsetof(powerpc_registers, vr) + 32 * 16 < 4096 * 16, "VRs in LDR Q range");

/* Host register assignments */
#define RCR0    19   /* x19 = pending CR0 result (callee-saved) */
#define RSTATE  20   /* x20 = regs pointer (callee-saved) */
#define RTMP0    0
#define RTMP1    1
#define RTMP2    2
#define RTMP3    3
#define RTMP4    4

/* FPR[n] is a 64-bit double */
#define PPCR_FPR(n) (PPCR_OFF(fpr) + (uint32_t)(n) * 8)

/* ---- PPC instruction field extraction ---- */
static inline uint32_t PPC_OPC(uint32_t op)  { return op >> 26; }
static inline uint32_t PPC_RD(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RS(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RA(uint32_t op)   { return (op >> 16) & 0x1F; }
static inline uint32_t PPC_RB(uint32_t op)   { return (op >> 11) & 0x1F; }
static inline int16_t  PPC_SIMM(uint32_t op) { return (int16_t)(op & 0xFFFF); }
static inline uint16_t PPC_UIMM(uint32_t op) { return (uint16_t)(op & 0xFFFF); }
static inline uint32_t PPC_XO(uint32_t op)   { return (op >> 1) & 0x3FF; }

/* ---- Emit helpers ---- */

/* ---- AltiVec Vector Register helpers ---- */
/* VR[n] is 128 bits */
#define PPCR_VR(n) (PPCR_OFF(vr) + (uint32_t)(n) * 16)

#endif /* A64_JIT_REGS_H */
