// Level 2: no annotation. The helper contains inline asm, becomes native on its
// own, and writes a variable that bytecode reads.
#include <stdio.h>

static unsigned cpu_features;
static unsigned long ticks;

#if defined(__x86_64__)
static void init_cpu(void) {
  unsigned a, b, c, d;
  __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(1));
  cpu_features = d | 1;      // bit 0 is always set so the test is deterministic
}
static inline unsigned long read_ticks(void) {
  unsigned lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((unsigned long)hi << 32) | lo;
}
#else
static void init_cpu(void) {
  unsigned long v;
  __asm__ volatile("mrs %0, midr_el1" : "=r"(v) :: "memory");
  cpu_features = 1;
}
static inline unsigned long read_ticks(void) {
  unsigned long v;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
  return v;
}
#endif

int main(void) {
  init_cpu();
  if (!(cpu_features & 1)) { puts("features"); return 1; }
  ticks = read_ticks();       // inlined by clang into main unless classified
  unsigned long t2 = read_ticks();
  if (t2 < ticks) { puts("ticks"); return 2; }
  puts("ok");
  return 0;
}
