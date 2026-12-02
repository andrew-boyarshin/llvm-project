/* Math library functions that clang emits as llvm.sin/llvm.pow/... intrinsics must select as libm calls. */
#include <math.h>
#include <stdio.h>

__attribute__((noinline)) double f(double x) {
  return sin(x) + cos(x) + pow(x, 2.5) + exp(x) + log(x) + exp2(x) + log10(x) + log2(x) + tan(x) + atan2(x, 1.0);
}
__attribute__((noinline)) float g(float x) { return sinf(x) + cosf(x) + powf(x, 2.5f) + expf(x) + logf(x); }

int main(void) {
  volatile double x = 1.5;
  volatile float y = 1.5f;
  double a = f(x);
  float b = g(y);
  double ra = sin(1.5) + cos(1.5) + pow(1.5, 2.5) + exp(1.5) + log(1.5) + exp2(1.5) + log10(1.5) + log2(1.5) + tan(1.5) + atan2(1.5, 1.0);
  if (fabs(a - ra) > 1e-9 || fabs((double)b - (sinf(1.5f) + cosf(1.5f) + powf(1.5f, 2.5f) + expf(1.5f) + logf(1.5f))) > 1e-3) {
    puts("FAIL");
    return 1;
  }
  puts("OK");
  return 0;
}
