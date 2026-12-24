/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io CUtil.
 *
 * Ghoti.io CUtil is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io CUtil is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Callee-saved registers, loaded with known values by a small assembly routine
 * rather than left to the compiler, for the fiber tests.  `register` and
 * `volatile` do not put a value in a callee-saved register, so a check written
 * with them can pass while a switch drops every one of them.
 *
 * gcu_test_regs_across() puts the values of @c in into every register the
 * processor's ABI says a call must preserve, calls @c fn, and reports in
 * @c out what each held afterwards.  gcu_test_regs_changed() counts the
 * differences.
 *
 * | processor | registers |
 * |---|---|
 * | x86-64 | rbx, r12-r15 |
 * | i686 | ebx, esi, edi, ebp |
 * | arm64 | x19-x28, d8-d15 |
 * | PowerPC, 32 and 64 bit | r14-r31, f14-f31, CR2-CR4; v20-v31 and VRSAVE where the processor has AltiVec |
 * | s390x | r6-r13, f8-f15 |
 * | sparc64 | the window registers l0-l7 and i0-i5; no FP register is preserved |
 *
 * Include it from exactly one translation unit of a program: it defines the
 * assembly routine.
 */

#ifndef GCU_TEST_FIBER_REGS_H
#define GCU_TEST_FIBER_REGS_H

#include <stddef.h>
#include <stdint.h>

#include <ghoti.io/cutil/fiber.h>

#if GCU_FIBER_SUPPORTED && !defined(_WIN32)
#define GCU_TEST_REGS 1
#endif

#ifdef GCU_TEST_REGS

#if defined(__powerpc__)
#include <sys/auxv.h>
#endif

/**
 * What the registers are loaded from and stored to.  The assembly below uses
 * the offsets: gpr 0, fpr 144, vr 288, cr 480, vrsave 484.
 */
typedef struct GCU_Test_Regs {
  union {
    uintptr_t word[18];
    uint64_t space[18];
  } gpr;
  uint64_t fpr[18];
  __attribute__((aligned(16))) uint64_t vr[24];
  uint32_t cr;
  uint32_t vrsave;
} GCU_Test_Regs;

#if defined(__x86_64__)
#define GCU_TEST_GPRS 5
#define GCU_TEST_FPRS 0
__asm__(
  ".text\n"
  ".p2align 4\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, @function\n"
  "gcu_test_regs_across_asm:\n"
  "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n"
  "  pushq %r14\n  pushq %r15\n  pushq %rdx\n"
  "  movq %rdi, %rax\n"
  "  movq 0(%rsi), %rbx\n  movq 8(%rsi), %r12\n  movq 16(%rsi), %r13\n"
  "  movq 24(%rsi), %r14\n  movq 32(%rsi), %r15\n"
  "  call *%rax\n"
  "  movq (%rsp), %rdx\n"
  "  movq %rbx, 0(%rdx)\n  movq %r12, 8(%rdx)\n  movq %r13, 16(%rdx)\n"
  "  movq %r14, 24(%rdx)\n  movq %r15, 32(%rdx)\n"
  "  popq %rdx\n  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n"
  "  popq %rbx\n  popq %rbp\n  ret\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);

#elif defined(__i386__)
#define GCU_TEST_GPRS 4
#define GCU_TEST_FPRS 0
__asm__(
  ".text\n"
  ".p2align 4\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, @function\n"
  "gcu_test_regs_across_asm:\n"
  "  pushl %ebp\n  pushl %ebx\n  pushl %esi\n  pushl %edi\n"
  "  subl $12, %esp\n"                  /* 16-byte aligned at the call */
  "  movl 36(%esp), %eax\n"
  "  movl 0(%eax), %ebx\n  movl 4(%eax), %esi\n"
  "  movl 8(%eax), %edi\n  movl 12(%eax), %ebp\n"
  "  call *32(%esp)\n"
  "  movl 40(%esp), %eax\n"
  "  movl %ebx, 0(%eax)\n  movl %esi, 4(%eax)\n"
  "  movl %edi, 8(%eax)\n  movl %ebp, 12(%eax)\n"
  "  addl $12, %esp\n"
  "  popl %edi\n  popl %esi\n  popl %ebx\n  popl %ebp\n  ret\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);

#elif defined(__aarch64__)
#define GCU_TEST_GPRS 10
#define GCU_TEST_FPRS 8
__asm__(
  ".text\n"
  ".p2align 4\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, %function\n"
  "gcu_test_regs_across_asm:\n"
  "  stp x29, x30, [sp, #-16]!\n"
  "  stp x19, x20, [sp, #-16]!\n  stp x21, x22, [sp, #-16]!\n"
  "  stp x23, x24, [sp, #-16]!\n  stp x25, x26, [sp, #-16]!\n"
  "  stp x27, x28, [sp, #-16]!\n"
  "  stp d8, d9, [sp, #-16]!\n  stp d10, d11, [sp, #-16]!\n"
  "  stp d12, d13, [sp, #-16]!\n  stp d14, d15, [sp, #-16]!\n"
  "  str x2, [sp, #-16]!\n"
  "  mov x9, x0\n  mov x10, x1\n"
  "  ldp x19, x20, [x10, #0]\n  ldp x21, x22, [x10, #16]\n"
  "  ldp x23, x24, [x10, #32]\n  ldp x25, x26, [x10, #48]\n"
  "  ldp x27, x28, [x10, #64]\n"
  "  ldp d8, d9, [x10, #144]\n  ldp d10, d11, [x10, #160]\n"
  "  ldp d12, d13, [x10, #176]\n  ldp d14, d15, [x10, #192]\n"
  "  blr x9\n"
  "  ldr x2, [sp]\n"
  "  stp x19, x20, [x2, #0]\n  stp x21, x22, [x2, #16]\n"
  "  stp x23, x24, [x2, #32]\n  stp x25, x26, [x2, #48]\n"
  "  stp x27, x28, [x2, #64]\n"
  "  stp d8, d9, [x2, #144]\n  stp d10, d11, [x2, #160]\n"
  "  stp d12, d13, [x2, #176]\n  stp d14, d15, [x2, #192]\n"
  "  add sp, sp, #16\n"
  "  ldp d14, d15, [sp], #16\n  ldp d12, d13, [sp], #16\n"
  "  ldp d10, d11, [sp], #16\n  ldp d8, d9, [sp], #16\n"
  "  ldp x27, x28, [sp], #16\n  ldp x25, x26, [sp], #16\n"
  "  ldp x23, x24, [sp], #16\n  ldp x21, x22, [sp], #16\n"
  "  ldp x19, x20, [sp], #16\n  ldp x29, x30, [sp], #16\n"
  "  ret\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);

#elif defined(__powerpc64__)
#define GCU_TEST_GPRS 18
#define GCU_TEST_FPRS 18
/* ELFv1: a function symbol names a descriptor, and a call through a pointer
 * loads the entry and the TOC from one.  The callee may write the parameter
 * save area at 48..111 of this frame, so nothing is kept below 112. */
__asm__(
  ".section \".opd\",\"aw\"\n"
  ".align 3\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  "gcu_test_regs_across_asm:\n"
  ".quad .L.gcu_test_regs_across_asm, .TOC.@tocbase, 0\n"
  ".text\n"
  ".p2align 4\n"
  ".type gcu_test_regs_across_asm, @function\n"
  ".L.gcu_test_regs_across_asm:\n"
  "  mflr 0\n  std 0, 16(1)\n  mfcr 0\n  stw 0, 8(1)\n"
  "  stdu 1, -624(1)\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  std \\n, 112+8*(\\n-14)(1)\n"
  "  stfd \\n, 256+8*(\\n-14)(1)\n"
  "  .endr\n"
  "  std 5, 400(1)\n  std 6, 408(1)\n"
  "  cmpdi 6, 0\n  beq 1f\n"
  "  .machine push\n  .machine altivec\n"
  "  mfspr 0, 256\n  stw 0, 608(1)\n"
  "  .irp n,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  li 7, 416+16*(\\n-20)\n  stvx \\n, 1, 7\n"
  "  li 7, 288+16*(\\n-20)\n  lvx \\n, 4, 7\n"
  "  .endr\n"
  "  lwz 0, 484(4)\n  mtspr 256, 0\n"
  "  .machine pop\n"
  "1:\n"
  "  lwz 0, 480(4)\n  mtcrf 0x38, 0\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  ld \\n, 8*(\\n-14)(4)\n"
  "  lfd \\n, 144+8*(\\n-14)(4)\n"
  "  .endr\n"
  "  std 2, 40(1)\n"
  "  ld 0, 0(3)\n  mtctr 0\n  ld 2, 8(3)\n  ld 11, 16(3)\n"
  "  bctrl\n"
  "  ld 2, 40(1)\n"
  "  ld 5, 400(1)\n  ld 6, 408(1)\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  std \\n, 8*(\\n-14)(5)\n"
  "  stfd \\n, 144+8*(\\n-14)(5)\n"
  "  .endr\n"
  "  mfcr 0\n  stw 0, 480(5)\n"
  "  cmpdi 6, 0\n  beq 2f\n"
  "  .machine push\n  .machine altivec\n"
  "  mfspr 0, 256\n  stw 0, 484(5)\n"
  "  .irp n,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  li 7, 288+16*(\\n-20)\n  stvx \\n, 5, 7\n"
  "  li 7, 416+16*(\\n-20)\n  lvx \\n, 1, 7\n"
  "  .endr\n"
  "  lwz 0, 608(1)\n  mtspr 256, 0\n"
  "  .machine pop\n"
  "2:\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  ld \\n, 112+8*(\\n-14)(1)\n"
  "  lfd \\n, 256+8*(\\n-14)(1)\n"
  "  .endr\n"
  "  addi 1, 1, 624\n"
  "  ld 0, 16(1)\n  mtlr 0\n  lwz 0, 8(1)\n  mtcrf 0x38, 0\n"
  "  blr\n"
  ".size gcu_test_regs_across_asm, .-.L.gcu_test_regs_across_asm\n"
);

#elif defined(__powerpc__)
#define GCU_TEST_GPRS 18
#define GCU_TEST_FPRS 18
__asm__(
  ".text\n"
  ".p2align 4\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, @function\n"
  "gcu_test_regs_across_asm:\n"
  "  mflr 0\n  stw 0, 4(1)\n"
  "  stwu 1, -448(1)\n"
  "  mfcr 0\n  stw 0, 8(1)\n"
  "  stmw 14, 16(1)\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  stfd \\n, 88+8*(\\n-14)(1)\n"
  "  .endr\n"
  "  stw 5, 432(1)\n  stw 6, 436(1)\n"
  "  cmpwi 6, 0\n  beq 1f\n"
  "  .machine push\n  .machine altivec\n"
  "  mfspr 0, 256\n  stw 0, 12(1)\n"
  "  .irp n,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  li 7, 240+16*(\\n-20)\n  stvx \\n, 1, 7\n"
  "  li 7, 288+16*(\\n-20)\n  lvx \\n, 4, 7\n"
  "  .endr\n"
  "  lwz 0, 484(4)\n  mtspr 256, 0\n"
  "  .machine pop\n"
  "1:\n"
  "  lwz 0, 480(4)\n  mtcrf 0x38, 0\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  lfd \\n, 144+8*(\\n-14)(4)\n"
  "  .endr\n"
  "  lmw 14, 0(4)\n"
  "  mtctr 3\n  bctrl\n"
  "  lwz 5, 432(1)\n  lwz 6, 436(1)\n"
  "  stmw 14, 0(5)\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  stfd \\n, 144+8*(\\n-14)(5)\n"
  "  .endr\n"
  "  mfcr 0\n  stw 0, 480(5)\n"
  "  cmpwi 6, 0\n  beq 2f\n"
  "  .machine push\n  .machine altivec\n"
  "  mfspr 0, 256\n  stw 0, 484(5)\n"
  "  .irp n,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  li 7, 288+16*(\\n-20)\n  stvx \\n, 5, 7\n"
  "  li 7, 240+16*(\\n-20)\n  lvx \\n, 1, 7\n"
  "  .endr\n"
  "  lwz 0, 12(1)\n  mtspr 256, 0\n"
  "  .machine pop\n"
  "2:\n"
  "  lmw 14, 16(1)\n"
  "  .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
  "  lfd \\n, 88+8*(\\n-14)(1)\n"
  "  .endr\n"
  "  lwz 0, 8(1)\n  mtcrf 0x38, 0\n"
  "  addi 1, 1, 448\n"
  "  lwz 0, 4(1)\n  mtlr 0\n"
  "  blr\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);

#elif defined(__s390x__)
#define GCU_TEST_GPRS 8
#define GCU_TEST_FPRS 8
__asm__(
  ".text\n"
  ".p2align 4\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, @function\n"
  "gcu_test_regs_across_asm:\n"
  "  stmg %r6, %r15, 48(%r15)\n"
  "  aghi %r15, -232\n"                 /* 160 for the callee, then ours */
  "  .irp n,8,9,10,11,12,13,14,15\n"
  "  std %f\\n, 160+8*(\\n-8)(%r15)\n"
  "  .endr\n"
  "  stg %r4, 224(%r15)\n"
  "  .irp n,8,9,10,11,12,13,14,15\n"
  "  ld %f\\n, 144+8*(\\n-8)(%r3)\n"
  "  .endr\n"
  "  lgr %r1, %r2\n"
  "  lmg %r6, %r13, 0(%r3)\n"
  "  basr %r14, %r1\n"
  "  lg %r1, 224(%r15)\n"
  "  stmg %r6, %r13, 0(%r1)\n"
  "  .irp n,8,9,10,11,12,13,14,15\n"
  "  std %f\\n, 144+8*(\\n-8)(%r1)\n"
  "  ld %f\\n, 160+8*(\\n-8)(%r15)\n"
  "  .endr\n"
  "  aghi %r15, 232\n"
  "  lmg %r6, %r15, 48(%r15)\n"
  "  br %r14\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);

#elif defined(__sparc__) && defined(__arch64__)
#define GCU_TEST_GPRS 14
#define GCU_TEST_FPRS 0
__asm__(
  ".text\n"
  ".align 16\n"
  ".globl gcu_test_regs_across_asm\n"
  ".hidden gcu_test_regs_across_asm\n"
  ".type gcu_test_regs_across_asm, #function\n"
  "gcu_test_regs_across_asm:\n"
  "  save %sp, -192, %sp\n"
  "  stx %i2, [%sp + 2047 + 176]\n"
  "  mov %i1, %g1\n"
  "  stx %i0, [%sp + 2047 + 184]\n"
  "  .irp n,0,1,2,3,4,5,6,7\n"
  "  ldx [%g1 + 8*\\n], %l\\n\n"
  "  .endr\n"
  "  .irp n,0,1,2,3,4,5\n"
  "  ldx [%g1 + 64 + 8*\\n], %i\\n\n"
  "  .endr\n"
  "  ldx [%sp + 2047 + 184], %g1\n"
  "  call %g1\n"
  "   nop\n"
  "  ldx [%sp + 2047 + 176], %g1\n"
  "  .irp n,0,1,2,3,4,5,6,7\n"
  "  stx %l\\n, [%g1 + 8*\\n]\n"
  "  .endr\n"
  "  .irp n,0,1,2,3,4,5\n"
  "  stx %i\\n, [%g1 + 64 + 8*\\n]\n"
  "  .endr\n"
  "  ret\n"
  "   restore\n"
  ".size gcu_test_regs_across_asm, .-gcu_test_regs_across_asm\n"
);
#else
#error "no register test for this processor"
#endif

#ifdef __cplusplus
extern "C"
#endif
void gcu_test_regs_across_asm(void (*fn)(void), const GCU_Test_Regs * in,
  GCU_Test_Regs * out, long vector_unit);

/** Whether this processor's vector registers are part of the check. */
static inline long gcu_test_regs_vectors(void) {
#if defined(__powerpc__)
  return (getauxval(AT_HWCAP) & PPC_FEATURE_HAS_ALTIVEC) != 0;
#else
  return 0;
#endif
}

static inline void gcu_test_regs_across(void (*fn)(void),
  const GCU_Test_Regs * in, GCU_Test_Regs * out) {
  gcu_test_regs_across_asm(fn, in, out, gcu_test_regs_vectors());
}

/** Distinct, non-zero, recognisable values for one side of a switch. */
static inline void gcu_test_regs_fill(uint64_t seed, GCU_Test_Regs * r) {
  uint64_t base = seed * 0x0101010101010101ull;
  for (int i = 0; i < 18; i++) {
    r->gpr.space[i] = 0;
    r->gpr.word[i] = (uintptr_t)(base + (uint64_t)(i + 1) * 0x1000193ull);
    r->fpr[i] = base + (uint64_t)(i + 33) * 0x1000193ull;
  }
  for (int i = 0; i < 24; i++) {
    r->vr[i] = base + (uint64_t)(i + 65) * 0x1000193ull;
  }
  r->cr = (uint32_t)base;
  r->vrsave = (uint32_t)(base >> 8) | 1u;
}

/** How many registers did not come back holding what they were given. */
static inline int gcu_test_regs_changed(const GCU_Test_Regs * in,
  const GCU_Test_Regs * out) {
  int bad = 0;
  for (int i = 0; i < GCU_TEST_GPRS; i++) {
    bad += in->gpr.word[i] != out->gpr.word[i];
  }
  for (int i = 0; i < GCU_TEST_FPRS; i++) {
    bad += in->fpr[i] != out->fpr[i];
  }
#if defined(__powerpc__)
  bad += (in->cr & 0x00fff000u) != (out->cr & 0x00fff000u); /* CR2..CR4 */
  if (gcu_test_regs_vectors()) {
    for (int i = 0; i < 24; i++) {
      bad += in->vr[i] != out->vr[i];
    }
    bad += in->vrsave != out->vrsave;
  }
#endif
  return bad;
}

#endif /* GCU_TEST_REGS */

#endif /* GCU_TEST_FIBER_REGS_H */
