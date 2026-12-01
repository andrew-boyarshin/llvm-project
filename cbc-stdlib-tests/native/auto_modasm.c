// Level 2: file-scope asm defines a function; it moves to the native part.
__asm__(".text\n.globl asm_fn\n.type asm_fn,@function\nasm_fn:\n  movl $42, %eax\n  ret\n"
        ".size asm_fn, .-asm_fn\n");
int asm_fn(void);
int main(void) { return asm_fn() == 42 ? 0 : 1; }
