/* A double that is narrowed to float and stored (aggregate initialisation of a struct of floats, a float array, a float
   pointer) must be converted: the store of a truncated FP value is a conversion plus a 32-bit store, not a raw store of the
   64-bit register. The reverse (float loaded and widened) goes through the same legal-operations tables. */
#include <stdio.h>

struct P { float value, vp, fp, lpx, parent; };

__attribute__((noinline)) void to_ptr(double a, float *out) { *out = (float)a; }
__attribute__((noinline)) void to_array(double a, double b, double c, double d, double e, float *out) {
  out[0] = (float)a; out[1] = (float)b; out[2] = (float)c; out[3] = (float)d; out[4] = (float)e;
}
__attribute__((noinline)) double from_struct(const struct P *p) { return p->value + p->vp * 2.0 + p->lpx * 4.0; }
__attribute__((noinline)) double via_struct(double v, double vp, double fp, double lpx, double parent) {
  struct P p = { (float)v, (float)vp, (float)fp, (float)lpx, (float)parent };
  return from_struct(&p);
}
__attribute__((noinline)) float widen_back(const float *in, double *out) { *out = (double)in[1]; return in[0]; }

int main(void) {
  float o[8] = { 0 };
  double w = 0;
  to_ptr(7.25, o);
  if (o[0] != 7.25f) { printf("FAIL to_ptr %g\n", (double)o[0]); return 1; }
  to_array(1316.0, 3.5, 1.0, 1.82778, 0.0, o);
  if (o[0] != 1316.0f || o[1] != 3.5f || o[2] != 1.0f || o[3] != (float)1.82778 || o[4] != 0.0f) {
    printf("FAIL to_array %g %g %g %g %g\n", (double)o[0], (double)o[1], (double)o[2], (double)o[3], (double)o[4]);
    return 1;
  }
  double s = via_struct(1316.0, 3.5, 1.0, 1.82778, 0.0);
  double want = 1316.0 + 3.5 * 2.0 + (double)(float)1.82778 * 4.0;
  if (s != want) { printf("FAIL via_struct %.17g != %.17g\n", s, want); return 1; }
  float r = widen_back(o, &w);
  if (r != 1316.0f || w != 3.5) { printf("FAIL widen_back %g %g\n", (double)r, w); return 1; }
  puts("OK");
  return 0;
}
