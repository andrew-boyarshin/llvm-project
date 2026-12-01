// Level 1: functions marked [[clang::cbc(native)]] are compiled to host code.
#include <stdio.h>
#include <stdlib.h>

typedef long (*cmp_fn)(long, long);

// --- native side (inline asm is not representable in CBC) ---
#if defined(__x86_64__)
#define ADD_ASM(a, b) __asm__("addq %1, %0" : "+r"(a) : "r"(b))
#else
#define ADD_ASM(a, b) __asm__("add %0, %0, %1" : "+r"(a) : "r"(b))
#endif

[[clang::cbc(native)]] long native_add(long a, long b) {
  ADD_ASM(a, b);
  return a;
}

// Native internal helper called from a native function (cloned into native).
static long helper_twice(long x) { return x * 2; }
[[clang::cbc(native)]] long native_twice_add(long a, long b) {
  long r = native_add(helper_twice(a), b);
  return r;
}

// Native function calling bytecode back (stub) with many arguments.
long cbc_sum8(long a, long b, long c, long d, long e, long f, long g, long h) {
  return a + b + c + d + e + f + g + h;
}
[[clang::cbc(native)]] long native_calls_cbc(long x) {
  return cbc_sum8(x, 1, 1, 1, 1, 1, 1, 1);
}

// Function pointer both ways.
long cbc_cmp(long a, long b) { return a - b; }
[[clang::cbc(native)]] cmp_fn native_get_cbc_cmp(void) { return cbc_cmp; }
[[clang::cbc(native)]] long native_call_ptr(cmp_fn f, long a, long b) { return f(a, b); }

// Native-owned global data and a constant table (cloned).
static long native_counter;
[[clang::cbc(native)]] long native_bump(void) { return ++native_counter; }
[[clang::cbc(native)]] const char *native_name(void) { return "native-string"; }

// Native constructor-style init goes through the bytecode static-init list.
static int ctor_ran;
__attribute__((constructor)) [[clang::cbc(native)]] void native_ctor(void) { ctor_ran = 1; }
[[clang::cbc(native)]] int native_ctor_ran(void) { return ctor_ran; }

int main(void) {
  if (native_add(40, 2) != 42) { puts("native_add"); return 1; }
  if (native_twice_add(20, 2) != 42) { puts("native_twice_add"); return 2; }
  if (native_calls_cbc(1) != 8) { puts("native_calls_cbc"); return 3; }
  cmp_fn f = native_get_cbc_cmp();
  if (f != cbc_cmp) { puts("fn ptr identity"); return 4; }
  if (native_call_ptr(cbc_cmp, 7, 3) != 4) { puts("native_call_ptr"); return 5; }
  native_bump();
  if (native_bump() != 2) { puts("native data"); return 6; }
  if (native_name()[0] != 'n') { puts("native string"); return 7; }
  if (!native_ctor_ran()) { puts("native ctor"); return 8; }
  puts("ok");
  return 0;
}
