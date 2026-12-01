// Level 2: long double / __float128 / _Float16 helpers fall back to native.
#include <stdio.h>

static double acc_ld(const double *p, int n) {
  long double s = 0;
  for (int i = 0; i < n; i++) s += p[i];
  return (double)s;
}
static long double ld_global = 1.5L;      // fp80 global used only by native code
static double use_global(void) { return (double)(ld_global * 2); }

#if defined(__x86_64__)
static __float128 acc_q(const double *p, int n) {
  __float128 s = 0;
  for (int i = 0; i < n; i++) s += p[i];
  return s;
}
static double q_sum(const double *p, int n) { return (double)acc_q(p, n); }
#endif

static float half_roundtrip(float x) { _Float16 h = (_Float16)x; return (float)h; }

int main(void) {
  double v[4] = {0.5, 1.5, 2.0, 4.0};
  if (acc_ld(v, 4) != 8.0) { puts("ld"); return 1; }
  if (use_global() != 3.0) { puts("ld global"); return 2; }
#if defined(__x86_64__)
  if (q_sum(v, 4) != 8.0) { puts("quad"); return 3; }
#endif
  if (half_roundtrip(1.5f) != 1.5f) { puts("half"); return 4; }
  puts("ok");
  return 0;
}
