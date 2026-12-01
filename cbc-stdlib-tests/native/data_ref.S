  .text
  .globl read_g
read_g:
  movq g_cbc@GOTPCREL(%rip), %rax
  movq (%rax), %rax
  ret
  .section .note.GNU-stack,"",@progbits
