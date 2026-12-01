  .text
  .globl nonpic_get
nonpic_get:
  movl $nonpic_data, %eax
  ret
  .data
nonpic_data:
  .long 1
  .section .note.GNU-stack,"",@progbits
