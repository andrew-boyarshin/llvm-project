// Calls hand-written assembly; the assembly calls back into CBC code.
#include <stdio.h>

long asm_add(long, long);
long asm_call_cb(long);

// Not default-visible: needs the "cbc-export" stub forced by the native input.
__attribute__((visibility("hidden"), noinline))
long cbc_cb(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j) {
  return a + b + c + d + e + f + g + h + i + j;
}

int main(void) {
  if (asm_add(40, 2) != 42) { puts("asm_add failed"); return 1; }
  long r = asm_call_cb(1);
  if (r != 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 9 + 10 + 1) { printf("cb failed: %ld\n", r); return 2; }
  puts("ok");
  return 0;
}
