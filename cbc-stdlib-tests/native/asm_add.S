// x86-64 SysV and AArch64 variants of the same two routines.
#if defined(__x86_64__)
  .text
  .globl asm_add
  .type asm_add,@function
asm_add:
  leaq (%rdi,%rsi), %rax
  ret
  .size asm_add, .-asm_add

  // long asm_call_cb(long x): returns cbc_cb(x, 2, ..., 10) + 1 (four stack arguments)
  .globl asm_call_cb
  .type asm_call_cb,@function
asm_call_cb:
  pushq %rbp
  movq %rsp, %rbp
  subq $32, %rsp
  movq $10, 24(%rsp)
  movq $9, 16(%rsp)
  movq $8, 8(%rsp)
  movq $7, 0(%rsp)
  movq $2, %rsi
  movq $3, %rdx
  movq $4, %rcx
  movq $5, %r8
  movq $6, %r9
  call cbc_cb@PLT
  addq $1, %rax
  leave
  ret
  .size asm_call_cb, .-asm_call_cb
  .section .note.GNU-stack,"",@progbits
#elif defined(__aarch64__)
  .text
  .globl asm_add
  .type asm_add,%function
asm_add:
  add x0, x0, x1
  ret
  .size asm_add, .-asm_add

  .globl asm_call_cb
  .type asm_call_cb,%function
asm_call_cb:
  // The frame record sits at the top of the frame; the outgoing stack arguments
  // (9 and 10) are at [sp, #0] and [sp, #8].
  sub sp, sp, #32
  stp x29, x30, [sp, #16]
  add x29, sp, #16
  mov x1, #2
  mov x2, #3
  mov x3, #4
  mov x4, #5
  mov x5, #6
  mov x6, #7
  mov x7, #8
  mov x9, #9
  str x9, [sp, #0]
  mov x9, #10
  str x9, [sp, #8]
  bl cbc_cb
  add x0, x0, #1
  ldp x29, x30, [sp, #16]
  add sp, sp, #32
  ret
  .size asm_call_cb, .-asm_call_cb
#endif
