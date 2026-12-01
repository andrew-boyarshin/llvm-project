// Level 2 on AArch64: real <arm_neon.h> (the default is -fcbc-simd=native).
// vaddq_f32 is generic IR (stays bytecode); vaddvq_f32/vpaddq use
// llvm.aarch64.neon.* (the function becomes native).
#include <arm_neon.h>
#include <stdio.h>

static float hsum(const float *p) { return vaddvq_f32(vld1q_f32(p)); }
static float sum_add(const float *a, const float *b) {
  float32x4_t s = vaddq_f32(vld1q_f32(a), vld1q_f32(b));
  float out[4];
  vst1q_f32(out, s);
  return out[0] + out[1] + out[2] + out[3];
}
int main(void) {
  float a[4] = {1, 2, 3, 4}, b[4] = {4, 3, 2, 1};
  if (hsum(a) != 10.0f) { puts("hsum"); return 1; }
  if (sum_add(a, b) != 20.0f) { puts("sum_add"); return 2; }
  puts("ok");
  return 0;
}
