// Level 2: real <immintrin.h>. _mm_add_ps is generic IR (stays bytecode);
// _mm_movemask_ps is llvm.x86.sse.movmsk.ps (the function becomes native).
#include <immintrin.h>
#include <stdio.h>

static int mask_of(const float *p) { return _mm_movemask_ps(_mm_loadu_ps(p)); }
static float sum4(const float *a, const float *b) {
  __m128 s = _mm_add_ps(_mm_loadu_ps(a), _mm_loadu_ps(b));
  float out[4];
  _mm_storeu_ps(out, s);
  return out[0] + out[1] + out[2] + out[3];
}
// A function with a vector signature: its caller is forced native.
static __m128 __attribute__((noinline)) twice(__m128 v) { return _mm_add_ps(v, v); }
static float use_twice(const float *p) {
  float out[4];
  _mm_storeu_ps(out, twice(_mm_loadu_ps(p)));
  return out[0] + out[3];
}

int main(void) {
  float a[4] = {-1, 2, -3, 4}, b[4] = {1, 1, 1, 1};
  if (mask_of(a) != 5) { printf("mask %d\n", mask_of(a)); return 1; }
  if (sum4(a, b) != 6.0f) { puts("sum4"); return 2; }
  if (use_twice(a) != 6.0f) { puts("twice"); return 3; }
  puts("ok");
  return 0;
}
