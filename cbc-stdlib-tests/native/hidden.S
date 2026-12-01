  .text
  .globl vendor_hidden
  .hidden vendor_hidden
  .type vendor_hidden,@function
vendor_hidden:
  ret
  .section .note.GNU-stack,"",@progbits
