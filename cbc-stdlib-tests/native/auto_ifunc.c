// Level 2: an ifunc and its resolver are host code (the resolver runs when the
// symbol is bound); the implementation stays bytecode behind a stub.
#include <stdio.h>
static int impl_a(void) { return 41; }
static int impl_b(void) { return 42; }
// A resolver runs when the relocation is processed (as in a native link), before the CPU model is initialized.
static void *resolve_pick(void) { __builtin_cpu_init(); return (__builtin_cpu_supports("sse2")) ? (void *)impl_b : (void *)impl_a; }
int pick(void) __attribute__((ifunc("resolve_pick")));
int main(void) {
  if (pick() != 42) { puts("ifunc"); return 1; }
  puts("ok");
  return 0;
}
