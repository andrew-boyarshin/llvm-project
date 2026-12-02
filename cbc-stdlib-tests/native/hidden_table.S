// Hidden native function and variable (agents/34): reachable from CBC only through the host's native table.
#if defined(__x86_64__)
  .text
  .globl nat_hidden_add
  .hidden nat_hidden_add
  .type nat_hidden_add,@function
nat_hidden_add:
  leal 7(%rdi), %eax
  ret
  .size nat_hidden_add, .-nat_hidden_add
  .data
  .globl nat_hidden_data
  .hidden nat_hidden_data
  .type nat_hidden_data,@object
  .size nat_hidden_data, 4
  .p2align 2
nat_hidden_data:
  .long 35
  .section .note.GNU-stack,"",@progbits
#elif defined(__aarch64__)
  .text
  .globl nat_hidden_add
  .hidden nat_hidden_add
  .type nat_hidden_add,%function
nat_hidden_add:
  add w0, w0, #7
  ret
  .size nat_hidden_add, .-nat_hidden_add
  .data
  .globl nat_hidden_data
  .hidden nat_hidden_data
  .type nat_hidden_data,%object
  .size nat_hidden_data, 4
  .p2align 2
nat_hidden_data:
  .word 35
  .section .note.GNU-stack,"",%progbits
#endif
